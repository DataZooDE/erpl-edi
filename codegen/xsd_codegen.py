#!/usr/bin/env python3
"""XSD -> C++ rule tables for edi::xsd (src/edi/edi_xsd.hpp). Python 3 stdlib only.

Usage: python3 codegen/xsd_codegen.py <schema_root> <out_dir>

Reads the Factur-X/ZUGFeRD CII profile schemas and UBL 2.1 Invoice/CreditNote from <schema_root>
(a Mustang checkout layout, see SCHEMA_SETS), and the KSeF FA(3) schema committed under
test/data/committed/ksef (LOCAL_SCHEMA_SETS), and writes src/edi/edi_xsd_gen_<id>.cpp plus
edi_xsd_gen_registry.cpp into <out_dir>. Only the XSD subset documented in edi_xsd.hpp is
supported; anything else raises XsdError naming the construct, file and line. Only types reachable
from the root elements are converted. Output is deterministic (no timestamps, no absolute paths).
Patterns are compiled here into NFA programs (an XSD regex subset, see compile_regex); there is no
regex engine at run time. Imports and includes are read from local files only: an absolute
schemaLocation must be mapped to a local directory (LOCAL_SCHEMA_SETS), it is never fetched.
"""
import collections
import os
import sys
from types import SimpleNamespace
from xml.parsers import expat

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def _manifest_commit(source="mustang-xsd"):
    """A pinned source commit, from test/data/MANIFEST.toml (the one place it is written down)."""
    import tomllib
    with open(os.path.join(REPO, "test", "data", "MANIFEST.toml"), "rb") as f:
        return tomllib.load(f)["source"][source]["commit"]


MUSTANG_COMMIT = _manifest_commit()
XSD_NS = "http://www.w3.org/2001/XMLSchema"
UNBOUNDED = 0xFFFFFFFF
NONE = 0xFFFFFFFF

SCHEMA_SETS = [
    ("cii-minimum", "ZF_260/MINIMUM/Factur-X_MINIMUM.xsd"),
    ("cii-basic-wl", "ZF_260/BASIC-WL/Factur-X_BASICWL.xsd"),
    ("cii-basic", "ZF_260/BASIC/Factur-X_BASIC.xsd"),
    ("cii-en16931", "ZF_260/EN16931/Factur-X_EN16931.xsd"),
    ("cii-extended", "ZF_260/EXTENDED/Factur-X_EXTENDED.xsd"),
    ("ubl-invoice", "UBL_21/maindoc/UBL-Invoice-2.1.xsd"),
    ("ubl-creditnote", "UBL_21/maindoc/UBL-CreditNote-2.1.xsd"),
]

# Schema sets committed in this repository: (id, root relative to the repo, main schema relative to the root,
# MANIFEST source, provenance label, {absolute schemaLocation prefix: local directory relative to the root}).
KSEF_ROOT = "test/data/committed/ksef"
KSEF_FA3_XSD = "schemy/FA/schemat_FA(3)_v1-0E.xsd"
LOCAL_SCHEMA_SETS = [
    ("ksef-fa3", KSEF_ROOT, KSEF_FA3_XSD, "ksef", "ksef-api",
     {"http://crd.gov.pl/xml/schematy/dziedzinowe/mf/2022/01/05/eD/DefinicjeTypy/": "schemy/FA/bazowe/"}),
]

BUILTINS = {
    "string": "String", "normalizedString": "NormalizedString", "token": "Token",
    "decimal": "Decimal", "integer": "Integer", "boolean": "Boolean", "date": "Date",
    "dateTime": "DateTime", "time": "Time", "anyURI": "AnyURI", "ID": "ID",
    "language": "Language", "base64Binary": "Base64Binary",
    "byte": "Byte", "int": "Int", "nonNegativeInteger": "NonNegativeInteger", "gYear": "GYear",
}
NUMERIC = {"Decimal", "Integer", "Byte", "Int", "NonNegativeInteger"}
TEMPORAL = {"Date", "DateTime", "GYear"}
# Facets beyond length and enumeration (FA(3), ADR 0009 decision 10): carried in a Facets row.
VALUE_FACETS = ("minInclusive", "maxInclusive", "minExclusive", "maxExclusive")
SUPPORTED_FACETS = {"minLength", "maxLength", "length", "enumeration", "pattern", "whiteSpace", "totalDigits",
                    "fractionDigits"} | set(VALUE_FACETS)
SKIPPABLE_FACETS = set()  # every facet XSD 1.0 defines for these types is supported now
# Constructs that make the generator fail wherever they occur in a converted component.
UNSUPPORTED_TAGS = {"group", "attributeGroup", "list", "key", "keyref", "unique", "redefine",
                    "all", "field", "selector", "notation"}
REGEX_MAX_STATES = 4096


class XsdError(Exception):
    pass


# ---------------------------------------------------------------- XSD regex -> NFA program
# The supported subset (ADR 0009 decision 10): literals, single-character escapes, `.`, classes and negated
# classes with ranges, `\d` (ASCII [0-9]: stricter than XSD's \p{Nd}) and `\s`, groups, alternation, `?`, `*`,
# `+` and `{n}`, `{n,}`, `{n,m}`. XSD patterns are anchored at both ends; `^` and `$` are ordinary characters.
# Anything else (class subtraction, \w, \i, \c, \p{..}, back references, ...) raises XsdError.
MAX_CP = 0x10FFFF
SINGLE_ESCAPES = {"n": 0x0A, "r": 0x0D, "t": 0x09}
META = set("\\|.-^?*+{}()[]$")
ESC_DIGIT = ((0x30, 0x39),)
ESC_SPACE = ((0x09, 0x0A), (0x0D, 0x0D), (0x20, 0x20))


def _norm_ranges(rs):
    out = []
    for lo, hi in sorted(rs):
        if out and lo <= out[-1][1] + 1:
            out[-1] = (out[-1][0], max(out[-1][1], hi))
        else:
            out.append((lo, hi))
    return tuple(out)


def _complement(rs):
    out, nxt = [], 0
    for lo, hi in _norm_ranges(rs):
        if lo > nxt:
            out.append((nxt, lo - 1))
        nxt = hi + 1
    if nxt <= MAX_CP:
        out.append((nxt, MAX_CP))
    return tuple(out)


class _RegexParser:
    """Recursive descent over the pattern; the AST is ('cls', ranges) | ('cat', [..]) | ('alt', [..]) |
    ('rep', node, min, max_or_None)."""

    def __init__(self, text, where):
        self.t, self.i, self.where = text, 0, where

    def fail(self, what):
        raise XsdError("%s: pattern %r: %s at offset %d (supported: classes, ranges, \\d, \\s, '.', groups, "
                       "alternation, ?*+ and {m,n})" % (self.where, self.t, what, self.i))

    def peek(self):
        return self.t[self.i] if self.i < len(self.t) else None

    def parse(self):
        node = self.alt()
        if self.i != len(self.t):
            self.fail("unexpected %r" % self.t[self.i])
        return node

    def alt(self):
        branches = [self.cat()]
        while self.peek() == "|":
            self.i += 1
            branches.append(self.cat())
        return branches[0] if len(branches) == 1 else ("alt", branches)

    def cat(self):
        items = []
        while self.peek() is not None and self.peek() not in "|)":
            items.append(self.quantified())
        return ("cat", items)

    def quantified(self):
        atom = self.atom()
        while True:
            c = self.peek()
            if c == "?":
                atom, self.i = ("rep", atom, 0, 1), self.i + 1
            elif c == "*":
                atom, self.i = ("rep", atom, 0, None), self.i + 1
            elif c == "+":
                atom, self.i = ("rep", atom, 1, None), self.i + 1
            elif c == "{":
                atom = ("rep", atom) + self.bounds()
            else:
                return atom

    def number(self):
        j = self.i
        while self.peek() is not None and self.peek().isascii() and self.peek().isdigit():
            self.i += 1
        if j == self.i:
            self.fail("expected a number in a quantifier")
        return int(self.t[j:self.i])

    def bounds(self):
        self.i += 1
        lo = self.number()
        hi = lo
        if self.peek() == ",":
            self.i += 1
            hi = None if self.peek() == "}" else self.number()
        if self.peek() != "}":
            self.fail("unterminated quantifier")
        self.i += 1
        if hi is not None and hi < lo:
            self.fail("quantifier {%d,%d} with max < min" % (lo, hi))
        return lo, hi

    def atom(self):
        c = self.peek()
        if c == "(":
            self.i += 1
            if self.peek() == "?":
                self.fail("unsupported group syntax")
            node = self.alt()
            if self.peek() != ")":
                self.fail("unbalanced parenthesis")
            self.i += 1
            return node
        if c == "[":
            return ("cls", self.char_class())
        if c == ".":
            self.i += 1
            return ("cls", _complement(((0x0A, 0x0A), (0x0D, 0x0D))))
        if c == "\\":
            return ("cls", self.escape())
        if c in "?*+{":
            self.fail("quantifier without an atom")
        if c in ")]}":
            self.fail("unbalanced %r" % c)
        self.i += 1
        return ("cls", ((ord(c), ord(c)),))

    def escape(self):
        self.i += 1
        c = self.peek()
        if c is None:
            self.fail("trailing backslash")
        self.i += 1
        if c == "d":
            return ESC_DIGIT
        if c == "s":
            return ESC_SPACE
        if c in SINGLE_ESCAPES:
            v = SINGLE_ESCAPES[c]
            return ((v, v),)
        if c in META:
            return ((ord(c), ord(c)),)
        self.i -= 2
        self.fail("unsupported escape \\%s" % c)

    def class_char(self):
        c = self.peek()
        if c is None:
            self.fail("unterminated character class")
        if c == "\\":
            rs = self.escape()
            return rs, len(rs) == 1 and rs[0][0] == rs[0][1]
        if c == "[":
            self.fail("unsupported nested class or class subtraction")
        self.i += 1
        return ((ord(c), ord(c)),), True

    def char_class(self):
        self.i += 1
        neg = self.peek() == "^"
        if neg:
            self.i += 1
        ranges, first = [], True
        while True:
            c = self.peek()
            if c is None:
                self.fail("unterminated character class")
            if c == "]" and not first:
                self.i += 1
                break
            if c == "-" and not first and self.t[self.i + 1:self.i + 2] == "[":
                self.fail("unsupported class subtraction")
            if c == "-" and not first and self.t[self.i + 1:self.i + 2] != "]":
                self.fail("'-' must be first or last in a class")
            rs, single = self.class_char()
            if single and self.peek() == "-" and self.t[self.i + 1:self.i + 2] not in ("]", "["):
                self.i += 1
                hi, single_hi = self.class_char()
                if not single_hi:
                    self.fail("a range ends in a multi-character escape")
                if hi[0][0] < rs[0][0]:
                    self.fail("reversed range")
                rs = ((rs[0][0], hi[0][0]),)
            ranges.extend(rs)
            first = False
        rs = _norm_ranges(ranges)
        return _complement(rs) if neg else rs


def compile_regex(text, where="pattern"):
    """An XSD regex -> (instructions, ranges): a Thompson NFA. Instructions are (op, x, y) with op 'C'
    (class: ranges[x:x+y]), 'S' (split to x and y), 'J' (jump to x), 'M' (match); jump targets are
    program-relative. Raises XsdError beyond the subset or the state cap."""
    ast = _RegexParser(text, where).parse()
    insts, ranges = [], []

    def emit(op, x=0, y=0):
        insts.append([op, x, y])
        if len(insts) > REGEX_MAX_STATES:
            raise XsdError("%s: pattern %r needs more than %d NFA states" % (where, text, REGEX_MAX_STATES))
        return len(insts) - 1

    def gen(n):
        kind = n[0]
        if kind == "cls":
            emit("C", len(ranges), len(n[1]))
            ranges.extend(n[1])
        elif kind == "cat":
            for c in n[1]:
                gen(c)
        elif kind == "alt":
            jumps = []
            for k, b in enumerate(n[1]):
                if k < len(n[1]) - 1:
                    split = emit("S")
                    insts[split][1] = len(insts)
                    gen(b)
                    jumps.append(emit("J"))
                    insts[split][2] = len(insts)
                else:
                    gen(b)
            for j in jumps:
                insts[j][1] = len(insts)
        else:  # rep
            _, sub, lo, hi = n
            for _ in range(lo):
                gen(sub)
            if hi is None:
                loop = emit("S")
                insts[loop][1] = len(insts)
                gen(sub)
                emit("J", loop)
                insts[loop][2] = len(insts)
            else:
                splits = []
                for _ in range(hi - lo):
                    sp = emit("S")
                    insts[sp][1] = len(insts)
                    splits.append(sp)
                    gen(sub)
                for sp in splits:
                    insts[sp][2] = len(insts)

    gen(ast)
    emit("M")
    return [tuple(i) for i in insts], ranges


def regex_match(program, text):
    """Reference matcher for the codegen tests (the C++ matcher in edi_xsd.cpp is the same algorithm)."""
    insts, ranges = program

    def closure(pcs):
        out, stack, seen = [], list(pcs), set()
        while stack:
            pc = stack.pop()
            if pc in seen:
                continue
            seen.add(pc)
            op, x, y = insts[pc]
            if op == "S":
                stack += [y, x]
            elif op == "J":
                stack.append(x)
            else:
                out.append(pc)
        return out

    cur = closure([0])
    for ch in text:
        cp = ord(ch)
        nxt = [pc + 1 for pc in cur if insts[pc][0] == "C"
               and any(lo <= cp <= hi for lo, hi in ranges[insts[pc][1]:insts[pc][1] + insts[pc][2]])]
        cur = closure(nxt)
        if not cur:
            return False
    return any(insts[pc][0] == "M" for pc in cur)


class Node:
    __slots__ = ("tag", "attrs", "children", "line", "nsmap", "doc")

    def __init__(self, tag, attrs, line, nsmap, doc):
        self.tag, self.attrs, self.children, self.line, self.nsmap, self.doc = tag, attrs, [], line, nsmap, doc

    def where(self):
        return "%s:%d" % (self.doc.path, self.line)

    def kids(self):
        return [c for c in self.children if c.tag not in ("annotation",)]


class Doc:
    def __init__(self, path):
        self.path = path
        self.root = None
        self.tns = ""
        self.efd = False
        self.afd = False


def parse_doc(path):
    doc = Doc(path)
    stack = []
    p = expat.ParserCreate()

    def start(name, attrs):
        nsmap = dict(stack[-1].nsmap) if stack else {}
        for k, v in attrs.items():
            if k == "xmlns":
                nsmap[""] = v
            elif k.startswith("xmlns:"):
                nsmap[k[6:]] = v
        pfx, _, local = name.rpartition(":")
        ns = nsmap.get(pfx, "")
        tag = local if ns == XSD_NS else "{%s}%s" % (ns, local)
        n = Node(tag, attrs, p.CurrentLineNumber, nsmap, doc)
        if stack:
            stack[-1].children.append(n)
        else:
            doc.root = n
        stack.append(n)

    p.StartElementHandler = start
    p.EndElementHandler = lambda name: stack.pop()
    try:
        with open(path, "rb") as f:
            p.Parse(f.read(), True)
    except (expat.ExpatError, OSError) as e:
        raise XsdError("%s: cannot parse: %s" % (path, e))
    r = doc.root
    if r is None or r.tag != "schema":
        raise XsdError("%s: not an xs:schema" % path)
    doc.tns = r.attrs.get("targetNamespace", "")
    doc.efd = r.attrs.get("elementFormDefault", "unqualified") == "qualified"
    doc.afd = r.attrs.get("attributeFormDefault", "unqualified") == "qualified"
    return doc


Spec = collections.namedtuple("Spec", "base min max enum ext", defaults=(None,))  # enum: tuple of str or None
# The facets beyond length/enumeration; None in Spec.ext when there are none (then the table row is unchanged).
#   ws: "" (the built-in's), "preserve", "replace" or "collapse"; patterns: one tuple of alternatives per
#   derivation step (all steps must match); min_incl..max_excl, fixed: lexical value or None; total/fraction:
#   int or -1; members: union member Specs (then base is "String" and nothing else is set but fixed).
Ext = collections.namedtuple("Ext", "ws patterns min_incl max_incl min_excl max_excl total fraction members fixed")
NO_EXT = Ext("", (), None, None, None, None, -1, -1, (), None)
WHITESPACE = {"": "Builtin", "preserve": "Preserve", "replace": "Replace", "collapse": "Collapse"}


class Info:
    """Build result of a complex type, before interning (attrs hold Specs, not indices)."""

    def __init__(self):
        self.attrs = []  # [(ns_str, name_str, Spec, required)]
        self.text_spec = None
        self.simple_content = False
        self.content = None
        self.mixed = False
        self.any_attr = False


class Model:
    def __init__(self):
        self.strings = [""]
        self._str = {"": 0}
        self.enum_values = []
        self.facets = []       # rows (ws, pattern_first, pattern_count, min_incl, max_incl, min_excl, max_excl,
        self._facets = {}      #       total, fraction, member_first, member_count, fixed)
        self.facet_lists = []  # regex indices (patterns) and simple type indices (union members)
        self.regexes = []      # (source string, first instruction, instruction count)
        self._regex = {}
        self.regex_insts = []
        self.regex_ranges = []
        self.simple_types = []
        self._simple = {}
        self.attrs = []
        self._attr_runs = {}
        self.particles = []
        self.particle_children = []
        self.complex_types = []
        self.roots = []
        self.globals = []  # [(ns_str_idx, name_str_idx, type_simple, type_index)], only with a lax wildcard
        self.sources = []
        self.skipped = []
        self.notes = []
        self.survey = collections.Counter()

    def s(self, text):
        i = self._str.get(text)
        if i is None:
            i = self._str[text] = len(self.strings)
            self.strings.append(text)
        return i

    def simple_index(self, spec):
        i = self._simple.get(spec)
        if i is None:
            if spec.enum is None:
                ef, ec = NONE, 0
            else:
                ef, ec = len(self.enum_values), len(spec.enum)
                self.enum_values.extend(self.s(v) for v in spec.enum)
            row = (spec.base, spec.min, spec.max, ef, ec)
            if spec.ext is not None:
                row += (self.facet_index(spec.ext),)
            i = self._simple[spec] = len(self.simple_types)
            self.simple_types.append(row)
        return i

    def regex_index(self, alternatives):
        """One derivation step's patterns (alternatives) as one NFA program."""
        key = tuple(alternatives)
        i = self._regex.get(key)
        if i is None:
            source = "|".join("(%s)" % a for a in key) if len(key) > 1 else key[0]
            insts, ranges = compile_regex(source)
            base_r = len(self.regex_ranges)
            self.regex_ranges.extend(ranges)
            first = len(self.regex_insts)
            self.regex_insts.extend((op, x + base_r if op == "C" else x, y) for op, x, y in insts)
            i = self._regex[key] = len(self.regexes)
            self.regexes.append((self.s(" | ".join(key)), first, len(insts)))
        return i

    def facet_index(self, ext):
        i = self._facets.get(ext)
        if i is None:
            regs = [self.regex_index(step) for step in ext.patterns]
            members = [self.simple_index(m) for m in ext.members]
            pf = len(self.facet_lists)
            self.facet_lists.extend(regs)
            mf = len(self.facet_lists)
            self.facet_lists.extend(members)
            opt = lambda v: NONE if v is None else self.s(v)
            i = self._facets[ext] = len(self.facets)
            self.facets.append((WHITESPACE[ext.ws], pf, len(regs), opt(ext.min_incl), opt(ext.max_incl),
                                opt(ext.min_excl), opt(ext.max_excl), ext.total, ext.fraction,
                                mf if members else 0, len(members), opt(ext.fixed)))
        return i

    def attr_run(self, attrs):
        rows = tuple((self.s(ns), self.s(n), self.simple_index(sp), req) for ns, n, sp, req in attrs)
        if not rows:
            return 0, 0
        first = self._attr_runs.get(rows)
        if first is None:
            first = self._attr_runs[rows] = len(self.attrs)
            self.attrs.extend(rows)
        return first, len(rows)


class Builder:
    def __init__(self, main_path, location_map=None):
        self.location_map = location_map or {}  # absolute schemaLocation prefix -> local directory
        self.model = Model()
        self.docs = {}
        self.ctypes, self.stypes, self.elements, self.attributes = {}, {}, {}, {}
        self.cx_index, self.cx_info, self.anon = {}, {}, {}
        self.stype_spec = {}
        self.main = self.load(main_path)

    # ---- loading
    def load(self, path):
        key = os.path.realpath(path)
        if key in self.docs:
            return self.docs[key]
        if not os.path.isfile(path):
            raise XsdError("schema file not found: %s" % path)
        doc = parse_doc(path)
        self.docs[key] = doc
        self.model.sources.append(path)
        for n in doc.root.children:
            if n.tag in ("import", "include"):
                loc = n.attrs.get("schemaLocation")
                if loc:
                    self.load(self.locate(n, path, loc))
            elif n.tag == "redefine":
                raise XsdError("%s: unsupported construct xs:redefine" % n.where())
        for n in doc.root.children:
            nm = n.attrs.get("name")
            reg = {"complexType": self.ctypes, "simpleType": self.stypes, "element": self.elements,
                   "attribute": self.attributes}.get(n.tag)
            if reg is not None and nm:
                reg[(doc.tns, nm)] = n
        stack = [doc.root]
        while stack:
            n = stack.pop()
            self.model.survey[n.tag] += 1
            stack.extend(n.children)
        return doc

    def locate(self, node, path, loc):
        """A schemaLocation as a local file: relative to the including file, or an absolute URI mapped to a
        local directory. Nothing is ever fetched."""
        if "://" not in loc:
            return os.path.join(os.path.dirname(path), loc)
        for prefix, local in sorted(self.location_map.items(), key=lambda kv: -len(kv[0])):
            if loc.startswith(prefix):
                rest = loc[len(prefix):]
                if not rest or "/" in rest or rest in (".", ".."):
                    break
                return os.path.join(local, rest)
        raise XsdError("%s: schemaLocation %r is not local and not mapped to a local directory (no network)"
                       % (node.where(), loc))

    # ---- helpers
    def qname(self, node, text):
        pfx, _, local = text.rpartition(":")
        if pfx and pfx not in node.nsmap:
            raise XsdError("%s: undeclared prefix '%s' in '%s'" % (node.where(), pfx, text))
        return node.nsmap.get(pfx, ""), local

    def reject(self, node):
        if node.tag in UNSUPPORTED_TAGS:
            raise XsdError("%s: unsupported construct xs:%s" % (node.where(), node.tag))

    def check_attrs(self, node, allowed):
        for a in node.attrs:
            if a not in allowed and not a.startswith("xmlns"):
                raise XsdError("%s: unsupported attribute '%s' on xs:%s" % (node.where(), a, node.tag))

    def occurs(self, node):
        mn = node.attrs.get("minOccurs", "1")
        mx = node.attrs.get("maxOccurs", "1")
        try:
            mn = int(mn)
            mx = UNBOUNDED if mx == "unbounded" else int(mx)
        except ValueError:
            raise XsdError("%s: bad minOccurs/maxOccurs" % node.where())
        return mn, mx

    # ---- simple types
    def builtin_spec(self, node, local):
        b = BUILTINS.get(local)
        if b is None:
            raise XsdError("%s: unsupported built-in type xs:%s" % (node.where(), local))
        return Spec(b, -1, -1, None)

    def spec_of_qname(self, node, text):
        ns, local = self.qname(node, text)
        if ns == XSD_NS:
            return self.builtin_spec(node, local)
        n = self.stypes.get((ns, local))
        if n is None:
            raise XsdError("%s: simple type '%s' not found" % (node.where(), text))
        if (ns, local) not in self.stype_spec:
            self.stype_spec[(ns, local)] = self.spec_of_simple_type(n)
        return self.stype_spec[(ns, local)]

    def spec_of_simple_type(self, st):
        self.check_attrs(st, {"name", "id"})
        kids = st.kids()
        if len(kids) != 1:
            raise XsdError("%s: malformed xs:simpleType" % st.where())
        r = kids[0]
        self.reject(r)
        if r.tag == "union":
            return self.union(r)
        if r.tag != "restriction":
            raise XsdError("%s: unsupported construct xs:%s in simpleType" % (r.where(), r.tag))
        return self.restrict(r)

    def union(self, u):
        self.check_attrs(u, {"memberTypes", "id"})
        members = [self.spec_of_qname(u, q) for q in u.attrs.get("memberTypes", "").split()]
        for c in u.kids():
            if c.tag != "simpleType":
                raise XsdError("%s: unsupported construct xs:%s in xs:union" % (c.where(), c.tag))
            members.append(self.spec_of_simple_type(c))
        if not members:
            raise XsdError("%s: xs:union without member types" % u.where())
        for m in members:
            if m.ext is not None and m.ext.members:
                raise XsdError("%s: nested xs:union unsupported" % u.where())
        return Spec("String", -1, -1, None, NO_EXT._replace(members=tuple(members)))

    def with_fixed(self, node, spec):
        """An element's or attribute's fixed value, checked like a one-value enumeration (rule xsd.fixed)."""
        if "fixed" not in node.attrs:
            return spec
        v = node.attrs["fixed"]
        self.check_value(node, spec, v)
        return spec._replace(ext=(spec.ext or NO_EXT)._replace(fixed=v))

    def check_value(self, node, spec, v):
        """A facet or fixed value must be a lexical value of the base (so the C++ side may assume it)."""
        import re
        pats = {"Decimal": r"[+-]?(\d+(\.\d*)?|\.\d+)", "Integer": r"[+-]?\d+", "Byte": r"[+-]?\d+",
                "Int": r"[+-]?\d+", "NonNegativeInteger": r"\+?\d+|-0+",
                "Date": r"-?\d{4,}-\d\d-\d\d(Z|[+-]\d\d:\d\d)?",
                "DateTime": r"-?\d{4,}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?(Z|[+-]\d\d:\d\d)?",
                "GYear": r"-?\d{4,}(Z|[+-]\d\d:\d\d)?"}
        p = pats.get(spec.base)
        if p is not None and not re.fullmatch(p, v.strip()):
            raise XsdError("%s: value %r is not a valid %s" % (node.where(), v, spec.base))

    def restrict(self, r, base=None):
        """simpleType restriction (or simpleContent restriction facets): inherit base, apply facets."""
        if base is None:
            inline = [c for c in r.kids() if c.tag == "simpleType"]
            if "base" in r.attrs:
                base = self.spec_of_qname(r, r.attrs["base"])
            elif inline:
                base = self.spec_of_simple_type(inline[0])
            else:
                raise XsdError("%s: restriction without base" % r.where())
        mn, mx, enum = base.min, base.max, None
        seen_enum = []
        ext = base.ext or NO_EXT
        if ext.members and any(f.tag not in ("simpleType", "attribute", "anyAttribute", "annotation")
                               for f in r.kids()):
            raise XsdError("%s: facets on a restriction of a union type unsupported" % r.where())
        step = []
        for f in r.kids():
            if f.tag in ("simpleType", "attribute", "anyAttribute"):
                continue
            self.reject(f)
            v = f.attrs.get("value")
            if f.tag in SKIPPABLE_FACETS:
                self.model.skipped.append("%s: facet xs:%s value=%r skipped (not representable)" %
                                          (f.where(), f.tag, v))
            elif f.tag == "minLength":
                mn = int(v)
            elif f.tag == "maxLength":
                mx = int(v)
            elif f.tag == "length":
                mn = mx = int(v)
            elif f.tag == "enumeration":
                seen_enum.append(v)
            elif f.tag == "pattern":
                compile_regex(v, f.where())  # fail here, naming the file and line
                step.append(v)
            elif f.tag == "whiteSpace":
                if v not in ("preserve", "replace", "collapse"):
                    raise XsdError("%s: bad whiteSpace value %r" % (f.where(), v))
                ext = ext._replace(ws=v)
            elif f.tag in VALUE_FACETS:
                if base.base not in NUMERIC | TEMPORAL:
                    raise XsdError("%s: facet xs:%s on %s unsupported" % (f.where(), f.tag, base.base))
                self.check_value(f, base, v)
                field = {"minInclusive": "min_incl", "maxInclusive": "max_incl", "minExclusive": "min_excl",
                         "maxExclusive": "max_excl"}[f.tag]
                ext = ext._replace(**{field: v.strip()})
            elif f.tag in ("totalDigits", "fractionDigits"):
                if base.base not in NUMERIC:
                    raise XsdError("%s: facet xs:%s on %s unsupported" % (f.where(), f.tag, base.base))
                ext = ext._replace(**{"total" if f.tag == "totalDigits" else "fraction": int(v)})
            else:
                raise XsdError("%s: unsupported facet xs:%s" % (f.where(), f.tag))
        if step:  # patterns of one derivation step are alternatives; steps must all match
            ext = ext._replace(patterns=ext.patterns + (tuple(step),))
        enum = tuple(seen_enum) if seen_enum else base.enum
        return Spec(base.base, mn, mx, enum, None if ext == NO_EXT else ext)

    # ---- attributes
    def attr_decl(self, a):
        self.check_attrs(a, {"name", "type", "use", "ref", "default", "fixed", "form", "id"})
        use = a.attrs.get("use", "optional")
        if use == "prohibited":
            raise XsdError("%s: unsupported attribute use=\"prohibited\"" % a.where())
        if "default" in a.attrs:
            self.model.notes.append("%s: attribute default ignored" % a.where())
        if "ref" in a.attrs:
            ns, local = self.qname(a, a.attrs["ref"])
            g = self.attributes.get((ns, local))
            if g is None:
                raise XsdError("%s: referenced attribute '%s' not found" % (a.where(), a.attrs["ref"]))
            return (ns, local, self.with_fixed(a, self.with_fixed(g, self.attr_spec(g))), use == "required")
        name = a.attrs.get("name")
        qualified = a.doc.afd if "form" not in a.attrs else a.attrs["form"] == "qualified"
        return (a.doc.tns if qualified else "", name, self.with_fixed(a, self.attr_spec(a)), use == "required")

    def attr_spec(self, a):
        if "type" in a.attrs:
            return self.spec_of_qname(a, a.attrs["type"])
        inline = [c for c in a.kids() if c.tag == "simpleType"]
        if inline:
            return self.spec_of_simple_type(inline[0])
        raise XsdError("%s: attribute without type (anySimpleType) unsupported" % a.where())

    def merge_attrs(self, base, kids, info):
        attrs = list(base)
        for k in kids:
            if k.tag == "attribute":
                d = self.attr_decl(k)
                for i, e in enumerate(attrs):
                    if e[:2] == d[:2]:
                        attrs[i] = d
                        break
                else:
                    attrs.append(d)
            elif k.tag == "anyAttribute":
                info.any_attr = True
                self.model.notes.append("%s: anyAttribute (undeclared attributes allowed)" % k.where())
        return attrs

    # ---- particles
    def particle(self, n):
        m = self.model
        self.reject(n)
        mn, mx = self.occurs(n)
        row = dict(kind=None, min=mn, max=mx, ns=0, name=0, type_simple=False, type_index=NONE,
                   first_child=0, child_count=0, any_ns="Any", target_ns=0, lax=False)
        if n.tag in ("sequence", "choice"):
            self.check_attrs(n, {"minOccurs", "maxOccurs", "id"})
            ids = [self.particle(c) for c in n.kids()]
            row.update(kind=n.tag.capitalize(), first_child=len(m.particle_children), child_count=len(ids))
            m.particle_children.extend(ids)
        elif n.tag == "any":
            self.check_attrs(n, {"minOccurs", "maxOccurs", "namespace", "processContents", "id"})
            ns = n.attrs.get("namespace", "##any")
            pc = n.attrs.get("processContents")
            if pc not in ("lax", "skip"):
                raise XsdError("%s: unsupported xs:any processContents=%r (need lax or skip)" % (n.where(), pc))
            if ns not in ("##any", "##other"):
                raise XsdError("%s: unsupported xs:any namespace=%r" % (n.where(), ns))
            row.update(kind="Any", any_ns="Any" if ns == "##any" else "Other", target_ns=m.s(n.doc.tns),
                       lax=pc == "lax")
            if pc == "skip":
                m.notes.append("%s: xs:any %s processContents=skip: content not validated" % (n.where(), ns))
        elif n.tag == "element":
            self.check_attrs(n, {"name", "type", "ref", "minOccurs", "maxOccurs", "form", "fixed", "id"})
            if "ref" in n.attrs:
                ns, local = self.qname(n, n.attrs["ref"])
                g = self.elements.get((ns, local))
                if g is None:
                    raise XsdError("%s: referenced element '%s' not found" % (n.where(), n.attrs["ref"]))
                decl, ens, name = g, ns, local
                if "fixed" in n.attrs:
                    raise XsdError("%s: fixed on an element reference unsupported" % n.where())
            else:
                decl, name = n, n.attrs.get("name")
                q = n.doc.efd if "form" not in n.attrs else n.attrs["form"] == "qualified"
                ens = n.doc.tns if q else ""
            simple, idx = self.element_type(decl)
            row.update(kind="Element", ns=m.s(ens), name=m.s(name), type_simple=simple, type_index=idx)
        else:
            raise XsdError("%s: unsupported particle xs:%s" % (n.where(), n.tag))
        m.particles.append(SimpleNamespace(**row))
        return len(m.particles) - 1

    def element_type(self, e):
        self.check_attrs(e, {"name", "type", "minOccurs", "maxOccurs", "form", "fixed", "id"})
        if "type" in e.attrs:
            ns, local = self.qname(e, e.attrs["type"])
            if ns == XSD_NS:
                return True, self.model.simple_index(self.with_fixed(e, self.builtin_spec(e, local)))
            if (ns, local) in self.ctypes:
                if "fixed" in e.attrs:
                    raise XsdError("%s: fixed on a complex-typed element unsupported" % e.where())
                return False, self.complex_index(ns, local)
            if (ns, local) in self.stypes:
                return True, self.model.simple_index(self.with_fixed(e, self.spec_of_qname(e, e.attrs["type"])))
            raise XsdError("%s: type '%s' not found" % (e.where(), e.attrs["type"]))
        for c in e.kids():
            if c.tag == "complexType":
                if "fixed" in e.attrs:
                    raise XsdError("%s: fixed on a complex-typed element unsupported" % e.where())
                return False, self.anon_complex(c)
            if c.tag == "simpleType":
                return True, self.model.simple_index(self.with_fixed(e, self.spec_of_simple_type(c)))
            self.reject(c)
        raise XsdError("%s: element '%s' without type (anyType) unsupported" % (e.where(), e.attrs.get("name")))

    # ---- complex types
    def complex_index(self, ns, local):
        k = (ns, local)
        if k not in self.cx_index:
            self.cx_index[k] = self.reserve()
            self.build_complex(self.ctypes[k], self.cx_index[k], local)
        return self.cx_index[k]

    def anon_complex(self, node):
        if id(node) not in self.anon:
            self.anon[id(node)] = self.reserve()
            self.build_complex(node, self.anon[id(node)], "")
        return self.anon[id(node)]

    def reserve(self):
        self.model.complex_types.append(None)
        return len(self.model.complex_types) - 1

    def info_of(self, node, ns, local):
        if ns == XSD_NS:
            raise XsdError("%s: unsupported base xs:%s for complex derivation" % (node.where(), local))
        if (ns, local) not in self.ctypes:
            raise XsdError("%s: base type '%s' not found" % (node.where(), local))
        idx = self.complex_index(ns, local)
        if idx not in self.cx_info:
            raise XsdError("%s: circular type derivation through '%s'" % (node.where(), local))
        return self.cx_info[idx]

    def build_complex(self, node, idx, name):
        m = self.model
        self.check_attrs(node, {"name", "mixed", "id"})
        info = Info()
        info.mixed = node.attrs.get("mixed") == "true"
        kids = node.kids()
        for k in kids:
            self.reject(k)
        first = kids[0] if kids else None
        if first is not None and first.tag == "simpleContent":
            self.simple_content(first, info)
        elif first is not None and first.tag == "complexContent":
            self.complex_content(first, info)
        else:
            parts = [k for k in kids if k.tag in ("sequence", "choice", "any", "element")]
            if len(parts) > 1:
                raise XsdError("%s: multiple content particles" % node.where())
            if parts:
                info.content = self.particle(parts[0])
            info.attrs = self.merge_attrs([], kids, info)
            for k in kids:
                if k.tag not in ("sequence", "choice", "any", "element", "attribute", "anyAttribute"):
                    raise XsdError("%s: unsupported construct xs:%s" % (k.where(), k.tag))
        self.cx_info[idx] = info
        af, ac = m.attr_run(info.attrs)
        m.complex_types[idx] = SimpleNamespace(
            name=m.s(name), content=NONE if info.content is None else info.content,
            simple_content=info.simple_content,
            text_type=m.simple_index(info.text_spec) if info.simple_content else 0,
            mixed=info.mixed, attr_first=af, attr_count=ac, any_attribute=info.any_attr)

    def simple_content(self, sc, info):
        kids = sc.kids()
        if len(kids) != 1 or kids[0].tag not in ("extension", "restriction"):
            raise XsdError("%s: unsupported simpleContent form" % sc.where())
        d = kids[0]
        self.check_attrs(d, {"base", "id"})
        for k in d.kids():
            self.reject(k)
        ns, local = self.qname(d, d.attrs["base"])
        base_attrs = []
        if ns != XSD_NS and (ns, local) in self.ctypes:
            b = self.info_of(d, ns, local)
            if not b.simple_content:
                raise XsdError("%s: simpleContent base '%s' has no simple content" % (d.where(), local))
            base_spec, base_attrs, info.any_attr = b.text_spec, b.attrs, b.any_attr
        else:
            base_spec = self.spec_of_qname(d, d.attrs["base"])
        info.simple_content = True
        info.text_spec = self.restrict(d, base_spec) if d.tag == "restriction" else base_spec
        info.attrs = self.merge_attrs(base_attrs, d.kids(), info)

    def complex_content(self, cc, info):
        kids = cc.kids()
        if len(kids) != 1 or kids[0].tag != "extension":
            raise XsdError("%s: unsupported complexContent (only extension)" % cc.where())
        if cc.attrs.get("mixed") == "true":
            info.mixed = True
        d = kids[0]
        self.check_attrs(d, {"base", "id"})
        ns, local = self.qname(d, d.attrs["base"])
        b = self.info_of(d, ns, local)
        if b.simple_content:
            raise XsdError("%s: complexContent extension of simple-content type '%s'" % (d.where(), local))
        info.mixed = info.mixed or b.mixed
        info.any_attr = b.any_attr
        kids = d.kids()
        own = [k for k in kids if k.tag in ("sequence", "choice", "any", "element")]
        if len(own) > 1:
            raise XsdError("%s: multiple content particles" % d.where())
        own_id = self.particle(own[0]) if own else None
        for k in kids:
            if k.tag not in ("sequence", "choice", "any", "element", "attribute", "anyAttribute"):
                raise XsdError("%s: unsupported construct xs:%s" % (k.where(), k.tag))
        if b.content is None or own_id is None:
            info.content = b.content if own_id is None else own_id
        else:
            m = self.model
            first = len(m.particle_children)
            m.particle_children.extend([b.content, own_id])
            m.particles.append(SimpleNamespace(kind="Sequence", min=1, max=1, ns=0, name=0, type_simple=False,
                                               type_index=NONE, first_child=first, child_count=2,
                                               any_ns="Any", target_ns=0, lax=False))
            info.content = len(m.particles) - 1
        info.attrs = self.merge_attrs(b.attrs, kids, info)

    # ---- roots
    def build(self):
        m = self.model
        for n in self.main.root.kids():
            if n.tag == "element" and "name" in n.attrs:
                simple, idx = self.element_type(n)
                if simple:
                    m.notes.append("%s: global element '%s' has a simple type: not a root" % (n.where(), n.attrs["name"]))
                    continue
                m.roots.append((m.s(self.main.tns), m.s(n.attrs["name"]), idx))
        if any(p.lax for p in m.particles):
            self.build_globals()
        return m

    def build_globals(self):
        """Every global element of the loaded schema documents, for elements met under a lax wildcard."""
        m = self.model
        rows = []
        for (ns, local), decl in sorted(self.elements.items()):
            mark = self.mark()
            try:
                simple, idx = self.element_type(decl)
            except XsdError as e:
                # unsupported construct (xmldsig/XAdES): roll back and treat the element as undeclared,
                # i.e. lax (children only); listed in the generated file so the gap is visible
                self.rollback(mark)
                m.skipped.append("global element {%s}%s treated as undeclared under lax wildcards: %s" % (ns, local, e))
                continue
            rows.append((m.s(ns), m.s(local), simple, idx))
        m.globals = rows

    def mark(self):
        m = self.model
        return (len(m.particles), len(m.particle_children), len(m.complex_types), set(self.cx_index),
                set(self.cx_info), set(self.anon), len(m.notes))

    def rollback(self, mark):
        """Undo a failed type build (interned strings, simple types and attribute runs may stay: unused)."""
        m = self.model
        np, npc, nct, cx, info, anon, notes = mark
        del m.particles[np:], m.particle_children[npc:], m.complex_types[nct:], m.notes[notes:]
        for d, keep in ((self.cx_index, cx), (self.cx_info, info), (self.anon, anon)):
            for k in set(d) - keep:
                del d[k]


def build_model(main_xsd, location_map=None):
    return Builder(main_xsd, location_map).build()


# ---------------------------------------------------------------- emission
def cstr(s):
    out = []
    for ch in s:
        o = ord(ch)
        if ch in '"\\':
            out.append("\\" + ch)
        elif 32 <= o < 127 and ch != "?":
            out.append(ch)
        else:
            out.extend("\\%03o" % b for b in ch.encode("utf-8"))
    return '"' + "".join(out) + '"'


def ident(set_id):
    return "kGen_" + set_id.replace("-", "_")


def fname(set_id):
    return "edi_xsd_gen_" + set_id.replace("-", "_") + ".cpp"


def emit_cpp(set_id, m, main_name, source_files, origin=("Mustang", None)):
    """origin: (label, commit) of the schema files; the commit defaults to the pinned Mustang commit."""
    label, commit = origin[0], origin[1] or MUSTANG_COMMIT
    def arr(ctype, name, rows, fmt):
        if not rows:
            return "const %s %s[1] = {};\n" % (ctype, name)
        body = "".join("\t%s,\n" % fmt(r) for r in rows)
        return "const %s %s[] = {\n%s};\n" % (ctype, name, body)

    u = lambda v: "kUnbounded" if v == UNBOUNDED else str(v)
    kinds = {"Element": "kE", "Sequence": "kS", "Choice": "kC", "Any": "kA"}
    b = lambda v: "true" if v else "false"
    o = []
    o.append("// GENERATED by codegen/xsd_codegen.py from %s + %s commit %s — do not edit; run make xsd_tables\n"
             % (", ".join(source_files), label, commit))
    for s in m.skipped:
        o.append("// skipped: %s\n" % s.replace("\n", " "))
    o.append('#include "edi_xsd.hpp"\n\nnamespace edi {\nnamespace xsd {\n\nextern const Schema %s;\n\nnamespace {\n'
             % ident(set_id))
    used = sorted({p.kind for p in m.particles}, key=list(kinds).index)
    o.append("constexpr ParticleKind %s;\n" % ", ".join("%s = ParticleKind::%s" % (kinds[k], k) for k in used))
    o.append(arr("char *const", "kStr", m.strings, cstr))
    o.append(arr("uint32_t", "kEnum", m.enum_values, str))
    o.append(arr("SimpleType", "kSimple", m.simple_types,
                 lambda t: "{Builtin::%s, %d, %d, %s, %d%s}" % (t[0], t[1], t[2], "kNone" if t[3] == NONE else t[3], t[4],
                                                              ", %d" % t[5] if len(t) > 5 else "")))
    o.append(arr("AttrDecl", "kAttrs", m.attrs, lambda a: "{%d, %d, %d, %s}" % (a[0], a[1], a[2], b(a[3]))))

    def prow(p):
        return "{%s, %s, %s, %d, %d, {%s, %s}, %d, %d, AnyNs::%s, %d, %s}" % (
            kinds[p.kind], p.min, u(p.max), p.ns, p.name, b(p.type_simple),
            "kNone" if p.type_index == NONE else p.type_index, p.first_child, p.child_count, p.any_ns, p.target_ns,
            b(p.lax))

    o.append(arr("Particle", "kParts", m.particles, prow))
    o.append(arr("uint32_t", "kKids", m.particle_children, str))
    o.append(arr("ComplexType", "kCx", m.complex_types, lambda c: "{%d, %s, %s, %d, %s, %d, %d, %s}" % (
        c.name, "kNone" if c.content == NONE else c.content, b(c.simple_content), c.text_type, b(c.mixed),
        c.attr_first, c.attr_count, b(c.any_attribute))))
    o.append(arr("RootDecl", "kRoots", m.roots, lambda r: "{%d, %d, %d}" % r))
    o.append(arr("GlobalDecl", "kGlobals", m.globals,
                 lambda g: "{%d, %d, {%s, %d}}" % (g[0], g[1], b(g[2]), g[3])))
    ext = ""
    if m.facets:  # only schemas with facets beyond length/enumeration: the CII/UBL tables stay as they were
        nn = lambda v: "kNone" if v == NONE else str(v)
        o.append(arr("Facets", "kFacets", m.facets, lambda f: "{WhiteSpace::%s, %d, %d, %s, %s, %s, %s, %d, %d, %d, %d, %s}"
                     % (f[0], f[1], f[2], nn(f[3]), nn(f[4]), nn(f[5]), nn(f[6]), f[7], f[8], f[9], f[10], nn(f[11]))))
        o.append(arr("uint32_t", "kFacetLists", m.facet_lists, str))
        o.append(arr("Regex", "kRegex", m.regexes, lambda r: "{%d, %d, %d}" % r))
        ops = {"C": "Class", "S": "Split", "J": "Jump", "M": "Match"}
        o.append(arr("RegexInst", "kRegexInsts", m.regex_insts, lambda i: "{RegexOp::%s, %d, %d}" % (ops[i[0]], i[1], i[2])))
        o.append(arr("RegexRange", "kRegexRanges", m.regex_ranges, lambda r: "{0x%X, 0x%X}" % r))
        ext = (", kFacets, %d, kFacetLists, %d, kRegex, %d, kRegexInsts, %d, kRegexRanges, %d"
               % (len(m.facets), len(m.facet_lists), len(m.regexes), len(m.regex_insts), len(m.regex_ranges)))
    o.append("} // namespace\n\n")
    src = "%s %s %s" % (label, commit[:7], main_name)
    n = len
    o.append("const Schema %s = {%s, %s, kStr, %d, kEnum, %d, kSimple, %d, kAttrs, %d, kParts, %d, kKids, %d, kCx, %d, "
             "kRoots, %d, kGlobals, %d%s};\n"
             % (ident(set_id), cstr(set_id), cstr(src), n(m.strings), n(m.enum_values), n(m.simple_types),
                n(m.attrs), n(m.particles), n(m.particle_children), n(m.complex_types), n(m.roots), n(m.globals), ext))
    o.append("\n} // namespace xsd\n} // namespace edi\n")
    return "".join(o)


def emit_registry(ids):
    o = ["// GENERATED by codegen/xsd_codegen.py — do not edit; run make xsd_tables\n",
         '#include "edi_xsd.hpp"\n\nnamespace edi {\nnamespace xsd {\n\n']
    o += ["extern const Schema %s;\n" % ident(i) for i in ids]
    o.append("\nconst std::vector<const Schema *> &AllSchemas() {\n\tstatic const std::vector<const Schema *> all = {\n")
    o += ["\t    &%s,\n" % ident(i) for i in ids]
    o.append("\t};\n\treturn all;\n}\n\nconst Schema *FindSchema(const std::string &id) {\n"
             "\tfor (const Schema *s : AllSchemas()) {\n\t\tif (id == s->id) {\n\t\t\treturn s;\n\t\t}\n\t}\n"
             "\treturn nullptr;\n}\n\n} // namespace xsd\n} // namespace edi\n")
    return "".join(o)


def generate(schema_root, out_dir):
    sets = []
    for sid, rel in SCHEMA_SETS:
        main = os.path.join(schema_root, rel)
        if not os.path.isfile(main):
            raise XsdError("missing main schema for %s: %s (run `make fixtures`)" % (sid, main))
        sets.append((sid, rel, main, schema_root, ("Mustang", None), None))
    for sid, root, rel, source, label, locations in LOCAL_SCHEMA_SETS:
        root = os.path.relpath(os.path.join(REPO, root))
        locmap = {k: os.path.join(root, v) for k, v in locations.items()}
        sets.append((sid, rel, os.path.join(root, rel), root, (label, _manifest_commit(source)), locmap))
    os.makedirs(out_dir, exist_ok=True)
    for sid, rel, main, root, origin, locmap in sets:
        m = build_model(main, locmap)
        srcs = sorted(os.path.relpath(p, root) for p in m.sources)
        with open(os.path.join(out_dir, fname(sid)), "w", encoding="utf-8", newline="\n") as f:
            f.write(emit_cpp(sid, m, rel, srcs, origin))
        skip = collections.Counter(s.split("facet xs:")[1].split(" ")[0] for s in m.skipped if "facet xs:" in s)
        unreach = {t: c for t, c in m.survey.items() if t in SKIPPABLE_FACETS | UNSUPPORTED_TAGS}
        sys.stderr.write("%-15s complex=%d simple=%d particles=%d attrs=%d strings=%d roots=%d skipped_facets=%s "
                         "files=%d anyAttribute/any notes=%d; unsupported tags anywhere in loaded files: %s\n" % (
                             sid, len(m.complex_types), len(m.simple_types), len(m.particles), len(m.attrs),
                             len(m.strings), len(m.roots), dict(skip) or 0, len(m.sources),
                             len(m.notes), unreach or "none"))
    with open(os.path.join(out_dir, "edi_xsd_gen_registry.cpp"), "w", encoding="utf-8", newline="\n") as f:
        f.write(emit_registry([s[0] for s in sets]))


def main(argv):
    if len(argv) != 3:
        sys.stderr.write(__doc__)
        return 2
    try:
        generate(argv[1], argv[2])
    except XsdError as e:
        sys.stderr.write("xsd_codegen: error: %s\n" % e)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

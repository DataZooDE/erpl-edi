"""Unit tests for codegen/xsd_codegen.py on tiny inline schemas (stdlib unittest).

Run: python3 -m unittest codegen/test_xsd_codegen.py
"""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xsd_codegen as G  # noqa: E402

NS = "urn:test:main"
HEAD = ('<?xml version="1.0"?>\n<xs:schema xmlns:xs="http://www.w3.org/2001/XMLSchema" '
        'xmlns:t="%s" targetNamespace="%s" %s>\n')


def schema(body, extra=""):
    return HEAD % (NS, NS, extra) + body + "\n</xs:schema>\n"


class Case(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.dir = self._tmp.name

    def write(self, text, name="main.xsd"):
        p = os.path.join(self.dir, name)
        with open(p, "w", encoding="utf-8") as f:
            f.write(text)
        return p

    def model(self, text, **kw):
        return G.build_model(self.write(text, **kw))

    # helpers over the model
    def root_content(self, m, i=0):
        r = m.roots[i]
        return m.complex_types[r[2]]

    def kids(self, m, p):
        return [m.particles[c] for c in m.particle_children[p.first_child:p.first_child + p.child_count]]


class TestParticles(Case):
    def test_sequence_choice_occurs(self):
        m = self.model(schema("""
<xs:element name="R"><xs:complexType><xs:sequence>
  <xs:element name="a" type="xs:string"/>
  <xs:choice minOccurs="0" maxOccurs="unbounded">
    <xs:element name="b" type="xs:string"/>
    <xs:element name="c" type="xs:string" minOccurs="0" maxOccurs="3"/>
  </xs:choice>
</xs:sequence></xs:complexType></xs:element>""", 'elementFormDefault="qualified"'))
        self.assertEqual(len(m.roots), 1)
        self.assertEqual(m.strings[0], "")
        self.assertEqual(m.strings[m.roots[0][1]], "R")
        ct = self.root_content(m)
        self.assertEqual(ct.name, 0)  # anonymous
        seq = m.particles[ct.content]
        self.assertEqual((seq.kind, seq.min, seq.max), ("Sequence", 1, 1))
        a, ch = self.kids(m, seq)
        self.assertEqual((a.kind, a.min, a.max, m.strings[a.name]), ("Element", 1, 1, "a"))
        self.assertEqual((ch.kind, ch.min, ch.max), ("Choice", 0, G.UNBOUNDED))
        b, c = self.kids(m, ch)
        self.assertEqual((m.strings[b.name], b.min, b.max), ("b", 1, 1))
        self.assertEqual((m.strings[c.name], c.min, c.max), ("c", 0, 3))
        self.assertTrue(b.type_simple)

    def test_ref_vs_local_and_qualification(self):
        # global element is always qualified; local is qualified only with elementFormDefault
        body = """
<xs:element name="G" type="xs:string"/>
<xs:element name="R"><xs:complexType><xs:sequence>
  <xs:element ref="t:G"/>
  <xs:element name="L" type="xs:string"/>
  <xs:element name="Q" type="xs:string" form="qualified"/>
</xs:sequence></xs:complexType></xs:element>"""
        m = self.model(schema(body))  # unqualified default
        g, l, q = self.kids(m, m.particles[self.root_content(m).content])
        self.assertEqual(m.strings[g.ns], NS)
        self.assertEqual(m.strings[l.ns], "")
        self.assertEqual(m.strings[q.ns], NS)
        m = self.model(schema(body, 'elementFormDefault="qualified"'))
        g, l, q = self.kids(m, m.particles[self.root_content(m).content])
        self.assertEqual(m.strings[l.ns], NS)
        # only the global element with a complex type is a root (a simple-typed global is not)
        self.assertEqual([m.strings[r[1]] for r in m.roots], ["R"])

    def test_any_other(self):
        m = self.model(schema("""
<xs:element name="R"><xs:complexType><xs:sequence>
  <xs:any namespace="##other" processContents="lax"/>
  <xs:any processContents="skip" minOccurs="0" maxOccurs="unbounded"/>
</xs:sequence></xs:complexType></xs:element>"""))
        a, b = self.kids(m, m.particles[self.root_content(m).content])
        self.assertEqual((a.kind, a.any_ns, m.strings[a.target_ns]), ("Any", "Other", NS))
        self.assertEqual((b.kind, b.any_ns, b.min, b.max), ("Any", "Any", 0, G.UNBOUNDED))

    def test_lax_any_emits_global_declarations(self):
        # processContents is kept per particle; with any lax wildcard, every global element is emitted
        # (sorted by namespace and name) so the validator can check known elements under it
        m = self.model(schema("""
<xs:element name="R"><xs:complexType><xs:sequence>
  <xs:any namespace="##other" processContents="lax"/>
  <xs:any processContents="skip" minOccurs="0"/>
</xs:sequence></xs:complexType></xs:element>
<xs:element name="D" type="xs:date"/>
<xs:element name="C"><xs:complexType><xs:sequence><xs:element ref="t:D"/></xs:sequence></xs:complexType></xs:element>"""))
        a, b = self.kids(m, m.particles[self.root_content(m).content])
        self.assertEqual((a.lax, b.lax), (True, False))
        names = [(m.strings[g[0]], m.strings[g[1]], g[2]) for g in m.globals]
        self.assertEqual([(ns, n) for ns, n, _ in names], [(NS, "C"), (NS, "D"), (NS, "R")])
        self.assertTrue(names[1][2])       # D: simple type
        self.assertFalse(names[0][2])      # C: complex type

    def test_no_lax_no_globals(self):
        m = self.model(schema("""
<xs:element name="R"><xs:complexType><xs:sequence>
  <xs:any processContents="skip"/>
</xs:sequence></xs:complexType></xs:element>
<xs:element name="D" type="xs:date"/>"""))
        self.assertEqual(m.globals, [])

    def test_mixed_and_any_attribute(self):
        m = self.model(schema("""
<xs:element name="R"><xs:complexType mixed="true"><xs:sequence>
  <xs:element name="a" type="xs:string" minOccurs="0"/></xs:sequence>
  <xs:anyAttribute/></xs:complexType></xs:element>"""))
        ct = self.root_content(m)
        self.assertTrue(ct.mixed)
        self.assertTrue(ct.any_attribute)

    def test_recursion_terminates(self):
        m = self.model(schema("""
<xs:complexType name="N"><xs:sequence>
  <xs:element name="child" type="t:N" minOccurs="0" maxOccurs="unbounded"/>
</xs:sequence></xs:complexType>
<xs:element name="R" type="t:N"/>"""))
        ct = self.root_content(m)
        (child,) = self.kids(m, m.particles[ct.content])
        self.assertFalse(child.type_simple)
        self.assertEqual(m.complex_types[child.type_index], ct)
        self.assertEqual(len(m.complex_types), 1)


class TestTypes(Case):
    def test_simple_content_extension_required_attribute(self):
        m = self.model(schema("""
<xs:complexType name="Amt"><xs:simpleContent><xs:extension base="xs:decimal">
  <xs:attribute name="currencyID" type="xs:token" use="required"/>
  <xs:attribute name="note" type="xs:string"/>
</xs:extension></xs:simpleContent></xs:complexType>
<xs:element name="R" type="t:Amt"/>"""))
        ct = self.root_content(m)
        self.assertTrue(ct.simple_content)
        self.assertEqual(m.simple_types[ct.text_type][0], "Decimal")
        attrs = m.attrs[ct.attr_first:ct.attr_first + ct.attr_count]
        self.assertEqual([(m.strings[a[1]], a[3], m.strings[a[0]]) for a in attrs],
                         [("currencyID", True, ""), ("note", False, "")])

    def test_simple_content_extension_inherits_and_adds(self):
        m = self.model(schema("""
<xs:complexType name="A"><xs:simpleContent><xs:extension base="xs:string">
  <xs:attribute name="x" type="xs:string" use="required"/></xs:extension></xs:simpleContent></xs:complexType>
<xs:complexType name="B"><xs:simpleContent><xs:extension base="t:A">
  <xs:attribute name="y" type="xs:string"/></xs:extension></xs:simpleContent></xs:complexType>
<xs:element name="R" type="t:B"/>"""))
        ct = self.root_content(m)
        names = [m.strings[a[1]] for a in m.attrs[ct.attr_first:ct.attr_first + ct.attr_count]]
        self.assertEqual(names, ["x", "y"])
        self.assertEqual(m.simple_types[ct.text_type][0], "String")

    def test_simple_content_restriction_narrows(self):
        m = self.model(schema("""
<xs:complexType name="A"><xs:simpleContent><xs:extension base="xs:string">
  <xs:attribute name="x" type="xs:string"/></xs:extension></xs:simpleContent></xs:complexType>
<xs:complexType name="B"><xs:simpleContent><xs:restriction base="t:A">
  <xs:maxLength value="5"/><xs:attribute name="x" type="xs:string" use="required"/>
</xs:restriction></xs:simpleContent></xs:complexType>
<xs:element name="R" type="t:B"/>"""))
        ct = self.root_content(m)
        self.assertEqual(m.simple_types[ct.text_type][:3], ("String", -1, 5))
        (a,) = m.attrs[ct.attr_first:ct.attr_first + ct.attr_count]
        self.assertTrue(a[3])  # the restriction overrides the attribute, not duplicates it

    def test_complex_content_extension_order(self):
        m = self.model(schema("""
<xs:complexType name="Base"><xs:sequence><xs:element name="a" type="xs:string"/></xs:sequence>
  <xs:attribute name="p" type="xs:string"/></xs:complexType>
<xs:complexType name="Der"><xs:complexContent><xs:extension base="t:Base">
  <xs:sequence><xs:element name="b" type="xs:string"/></xs:sequence>
  <xs:attribute name="q" type="xs:string" use="required"/></xs:extension></xs:complexContent></xs:complexType>
<xs:element name="R" type="t:Der"/>"""))
        ct = self.root_content(m)
        seq = m.particles[ct.content]
        self.assertEqual(seq.kind, "Sequence")
        outer = self.kids(m, seq)
        self.assertEqual(len(outer), 2)
        self.assertEqual([m.strings[self.kids(m, o)[0].name] for o in outer], ["a", "b"])
        self.assertEqual([m.strings[a[1]] for a in m.attrs[ct.attr_first:ct.attr_first + ct.attr_count]], ["p", "q"])

    def test_facets_enum_and_length(self):
        m = self.model(schema("""
<xs:simpleType name="Code"><xs:restriction base="xs:token">
  <xs:enumeration value="A"/><xs:enumeration value="B"/><xs:length value="1"/></xs:restriction></xs:simpleType>
<xs:element name="R"><xs:complexType><xs:sequence>
  <xs:element name="c" type="t:Code"/><xs:element name="d" type="t:Code"/></xs:sequence></xs:complexType></xs:element>"""))
        c, d = self.kids(m, m.particles[self.root_content(m).content])
        self.assertEqual(c.type_index, d.type_index)  # identical simple types are deduplicated
        base, mn, mx, ef, ec = m.simple_types[c.type_index]
        self.assertEqual((base, mn, mx, ec), ("Token", 1, 1, 2))
        self.assertEqual([m.strings[v] for v in m.enum_values[ef:ef + ec]], ["A", "B"])

    def test_named_simple_type_restricting_named(self):
        m = self.model(schema("""
<xs:simpleType name="S1"><xs:restriction base="xs:string"><xs:minLength value="2"/><xs:maxLength value="9"/></xs:restriction></xs:simpleType>
<xs:simpleType name="S2"><xs:restriction base="t:S1"><xs:maxLength value="4"/></xs:restriction></xs:simpleType>
<xs:element name="R"><xs:complexType><xs:sequence><xs:element name="v" type="t:S2"/></xs:sequence></xs:complexType></xs:element>"""))
        (v,) = self.kids(m, m.particles[self.root_content(m).content])
        self.assertEqual(m.simple_types[v.type_index][:3], ("String", 2, 4))

    def test_unsupported_constructs_name_the_construct(self):
        for body, word in [
            ('<xs:group name="g"><xs:sequence/></xs:group><xs:element name="R"><xs:complexType><xs:group ref="t:g"/></xs:complexType></xs:element>', "group"),
            ('<xs:simpleType name="U"><xs:union memberTypes="xs:string xs:int"/></xs:simpleType><xs:element name="R" type="t:U"/>', "union"),
        ]:
            with self.assertRaises(G.XsdError) as cm:
                self.model(schema(body))
            self.assertIn(word, str(cm.exception))
            self.assertIn("main.xsd", str(cm.exception))

    def test_unsupported_pattern_is_skipped_and_reported(self):
        m = self.model(schema("""
<xs:simpleType name="P"><xs:restriction base="xs:string"><xs:pattern value="[A-Z]+"/><xs:maxLength value="3"/></xs:restriction></xs:simpleType>
<xs:element name="R" type="t:P"/>"""))
        self.assertTrue(any("pattern" in s for s in m.skipped))
        self.assertEqual(m.simple_types[0][:3], ("String", -1, 3))


class TestImportsAndOutput(Case):
    def test_import_resolves_relative_and_namespaces(self):
        self.write('<xs:schema xmlns:xs="http://www.w3.org/2001/XMLSchema" targetNamespace="urn:test:lib" '
                   'elementFormDefault="qualified"><xs:complexType name="L"><xs:sequence>'
                   '<xs:element name="x" type="xs:string"/></xs:sequence></xs:complexType></xs:schema>',
                   name="lib.xsd")
        m = self.model(schema('<xs:import namespace="urn:test:lib" schemaLocation="lib.xsd"/>'
                              '<xs:element name="R" type="l:L"/>', 'xmlns:l="urn:test:lib"'))
        (x,) = self.kids(m, m.particles[self.root_content(m).content])
        self.assertEqual(m.strings[x.ns], "urn:test:lib")

    def test_deterministic_output(self):
        p = self.write(schema("""
<xs:element name="R"><xs:complexType><xs:sequence><xs:element name="a" type="xs:string"/></xs:sequence>
<xs:attribute name="z" type="xs:string"/></xs:complexType></xs:element>"""))
        a = G.emit_cpp("cii-minimum", G.build_model(p), "main.xsd", ["main.xsd"])
        b = G.emit_cpp("cii-minimum", G.build_model(p), "main.xsd", ["main.xsd"])
        self.assertEqual(a, b)
        self.assertIn("GENERATED by codegen/xsd_codegen.py", a)
        self.assertIn("do not edit; run make xsd_tables", a)
        self.assertIn("kGen_cii_minimum", a)
        self.assertNotIn(self.dir, a)  # no absolute paths -> reproducible across machines


if __name__ == "__main__":
    unittest.main()

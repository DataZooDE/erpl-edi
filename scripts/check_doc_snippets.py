#!/usr/bin/env python3
"""scripts/check_doc_snippets.py -- every SQL block in the docs runs, every function named exists.

Usage:
    python3 scripts/check_doc_snippets.py [--live] [--out PATH] [FILE ...]

Scans README.md, docs/**/*.md, examples/**/README.md and the Claude Code plugin's markdown
(plugins/erpl-edi/**/*.md: skills, their references, commands) -- or only the FILE arguments --
and runs every ```sql fence against the built shell with erpl_edi loaded:

- Blocks run in one temporary directory populated by scripts/doc_snippets/fixtures.sh (the
  test/ is linked in, so docs use test/data/committed/... paths), files in path order, so a guide
  can use a file an earlier guide wrote. A block runs after the earlier blocks of the same
  file that passed, so a page builds on itself the way a reader follows it.
- LIVE blocks are marked "-- requires: secret" (an LLM or signing key). They are skipped unless
  --live is given.
- SKIP-IDOC-R1: a block calling invoic02_to_invoice(_fields) when no erpl_idoc with R1/R2 is at hand
  (ERPL_EDI_IDOC_R1_EXT_DIR or build/erpl_idoc_local; until that erpl_idoc release exists).
- SKIP-NETWORK: INSTALL, s3://, gs://, http(s)://, az:// -- never run. The exception is the IDoc pages'
  "INSTALL erpl_idoc FROM community; LOAD erpl_idoc;": with erpl_idoc in build/erpl_idoc_ext (make idoc_extension)
  the block runs against that copy.
- SYNOPSIS (keyed in scripts/doc_snippets/synopsis.txt by "file<TAB>first SQL line"):
  shape-only text, never run.
- EXPECTED-ERROR (keyed the same way in expected_errors.txt): must fail; passing is a FAIL.

It also resolves every read_*/document_*/pdf_*/edi_* name written in a code span, a fence, or before "(" in
the scanned markdown against duckdb_functions(), every erpl_edi_* name against
duckdb_functions()/duckdb_settings(), every erpl-edi-<skill> and /erpl-edi:<command> against the plugin's
directories; an unknown name is a FAIL. Names that are fine without being registered go in
scripts/doc_snippets/allowed_names.txt ("name<TAB>reason"). Finally it checks the plugin's
manifests and every skill's frontmatter (name = directory, a description).

Writes a TSV (status, file, line, first SQL line, detail) to --out (default
build/doc-snippets.tsv) and prints
    check_doc_snippets: P PASS, F FAIL, B BLOCKED, L LIVE-SKIP, E EXPECTED-ERROR, S SYNOPSIS, N SKIP-NETWORK
A page runs once, as one script: a block that fails stops the page, and the blocks after it are
BLOCKED. Exit 0 when clean, 1 on any FAIL or BLOCKED, 2 when the shell or the extension is missing.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(SCRIPT_DIR)
SUPPORT_DIR = os.path.join(SCRIPT_DIR, "doc_snippets")

FENCE_RE = re.compile(r"^```[ \t]*([A-Za-z0-9_+-]*)[ \t]*$")
NETWORK_RE = re.compile(r"\bINSTALL\b|https?://|s3://|gs://|az://", re.IGNORECASE)
IDOC_INSTALL = "INSTALL erpl_idoc FROM community; LOAD erpl_idoc;"
# The reverse (invoic02_to_invoice, ADR 0011) needs erpl_idoc with R1/R2, not yet in a community release: with a local
# build in ERPL_EDI_IDOC_R1_EXT_DIR (make/edi.mk) every IDoc block runs against it; without one, the blocks that call
# the reverse are SKIP-IDOC-R1.
IDOC_R1_EXT_DIR = os.environ.get("ERPL_EDI_IDOC_R1_EXT_DIR") or ""
if not IDOC_R1_EXT_DIR and os.path.isdir(os.path.join(REPO_ROOT, "build", "erpl_idoc_local")):
    IDOC_R1_EXT_DIR = os.path.join(REPO_ROOT, "build", "erpl_idoc_local")
IDOC_EXT_DIR = (IDOC_R1_EXT_DIR or os.environ.get("ERPL_EDI_IDOC_EXT_DIR")
                or os.path.join(REPO_ROOT, "build", "erpl_idoc_ext"))
IDOC_REVERSE_RE = re.compile(r"\binvoic02_to_invoice(_fields)?\s*\(")
# A block that needs a secret (an LLM key, a signing key) says so: "-- requires: secret".
LIVE_RE = re.compile(r"--\s*requires:\s*secret", re.IGNORECASE)
NAME_RE = re.compile(
    r"\b(read_(?:document|invoice|order\w*|despatch_advice|receiving_advice|delivery_schedule|engineering_data)"
    r"|document_[a-z0-9_]+|pdf_attachments|xades_[a-z0-9_]+|edi_[a-z0-9_]+|erpl_edi_[a-z0-9_]+"
    r"|invoice_to_[a-z0-9_]+|invoic02_[a-z0-9_]+)\b")
SETTING_RE = re.compile(r"\b(erpl_edi_[a-z0-9_]+)\b")
SKILL_RE = re.compile(r"(?<![\w/.-])(erpl-edi-[a-z0-9-]*[a-z0-9])\b")
COMMAND_RE = re.compile(r"/erpl-edi:([a-z0-9-]+)")
# Doc SQL may only read files that ship with the repository.
FIXTURE_RE = re.compile(r"test/data/(?!committed/|xsd_mutants/|hostile/|edge/|edi_edge/|debris/|assets/|ksef/|xades/)[A-Za-z0-9_./-]+")
PLUGIN_DIR = os.path.join(REPO_ROOT, "plugins", "erpl-edi")
CODE_SPAN_RE = re.compile(r"`([^`\n]+)`")


def env(name, default=""):
    return os.environ.get(name) or default


def default_files():
    files = []
    if os.path.exists(os.path.join(REPO_ROOT, "README.md")):
        files.append("README.md")
    for scan in ("docs", "examples", "plugins"):
        base = os.path.join(REPO_ROOT, scan)
        for root, dirs, names in os.walk(base):
            dirs.sort()
            for n in sorted(names):
                if n.endswith(".md") and (scan != "examples" or n == "README.md"):
                    files.append(os.path.relpath(os.path.join(root, n), REPO_ROOT))
    return files


def sql_blocks(text):
    lines = text.splitlines()
    out, i = [], 0
    while i < len(lines):
        m = FENCE_RE.match(lines[i].strip())
        if m and m.group(1).lower() == "sql":
            start, body = i + 1, []
            i += 1
            while i < len(lines) and lines[i].strip() != "```":
                body.append(lines[i])
                i += 1
            out.append(("\n".join(body), start))
        i += 1
    return out


def first_line(block):
    for line in block.splitlines():
        s = line.strip()
        if s and not s.startswith("--"):
            return s
    return block.strip().splitlines()[0] if block.strip() else ""


def keyed(path):
    p = os.path.join(SUPPORT_DIR, path)
    if not os.path.exists(p):
        return set()
    with open(p, encoding="utf-8") as f:
        return {l.rstrip("\n") for l in f if l.strip() and not l.startswith("#")}


def plugin_names(sub, suffix):
    base = os.path.join(PLUGIN_DIR, sub)
    if not os.path.isdir(base):
        return set()
    return {n[: -len(suffix)] if suffix else n for n in os.listdir(base)
            if (n.endswith(suffix) if suffix else os.path.isdir(os.path.join(base, n)))}


def frontmatter(text):
    m = re.match(r"^---\n(.*?)\n---\n", text, re.S)
    if not m:
        return None
    out, key = {}, None
    for line in m.group(1).splitlines():
        k = re.match(r"^([A-Za-z0-9_-]+):\s*(.*)$", line)
        if k:
            key = k.group(1)
            out[key] = k.group(2).strip()
        elif key and line.startswith(" "):
            out[key] = (out[key] + " " + line.strip()).strip()
    return out


def check_plugin(add):
    """Manifests and frontmatter: what `claude plugin validate` would refuse, plus our naming rules."""
    import json
    if not os.path.isdir(PLUGIN_DIR):
        return
    try:
        market = json.load(open(os.path.join(REPO_ROOT, ".claude-plugin", "marketplace.json"), encoding="utf-8"))
        plugin = json.load(open(os.path.join(PLUGIN_DIR, ".claude-plugin", "plugin.json"), encoding="utf-8"))
    except (OSError, ValueError) as e:
        add("FAIL", "plugins/erpl-edi", 0, "manifest", f"unreadable manifest: {e}")
        return
    entries = [p for p in market.get("plugins", []) if p.get("source") == "./plugins/erpl-edi"]
    if not entries or entries[0].get("name") != plugin.get("name"):
        add("FAIL", ".claude-plugin/marketplace.json", 0, "manifest",
            "no entry with source ./plugins/erpl-edi and the name of plugin.json")
    if not re.fullmatch(r"\d{4}\.\d{2}\.\d{2}", str(plugin.get("version", ""))):
        add("FAIL", "plugins/erpl-edi/.claude-plugin/plugin.json", 0, "manifest", "version is not a tag date")
    # The plugin's version is the newest release in CHANGELOG.md ("## v2026.12.15 ..."), so both move at a tag.
    try:
        released = re.findall(r"^## v(\d{4}\.\d{2}\.\d{2})\b", open(os.path.join(REPO_ROOT, "CHANGELOG.md"),
                                                                    encoding="utf-8").read(), re.M)
    except OSError:
        released = []
    if not released:
        add("FAIL", "CHANGELOG.md", 0, "manifest", "no released version (a heading '## vYYYY.MM.DD')")
    elif str(plugin.get("version", "")) != released[0]:
        add("FAIL", "plugins/erpl-edi/.claude-plugin/plugin.json", 0, "manifest",
            f"version {plugin.get('version')} is not the newest release in CHANGELOG.md (v{released[0]}): at a release, "
            "rename '## Unreleased' to '## vYYYY.MM.DD' and set plugin.json's version to the same date")
    for kind, sub, fname in (("skill", "skills", "SKILL.md"), ("command", "commands", None)):
        base = os.path.join(PLUGIN_DIR, sub)
        for n in sorted(os.listdir(base)) if os.path.isdir(base) else []:
            path = os.path.join(base, n, fname) if fname else os.path.join(base, n)
            rel = os.path.relpath(path, REPO_ROOT)
            if fname and not os.path.isfile(path):
                add("FAIL", rel, 0, "frontmatter", "skill directory without SKILL.md")
                continue
            if not fname and not n.endswith(".md"):
                continue
            fm = frontmatter(open(path, encoding="utf-8").read())
            if fm is None:
                add("FAIL", rel, 1, "frontmatter", "no frontmatter")
                continue
            if fname and fm.get("name") != n:
                add("FAIL", rel, 1, "frontmatter", f"name {fm.get('name')!r} differs from the directory {n!r}")
            desc = fm.get("description", "").strip("> ")
            if len(desc) < 40:
                add("FAIL", rel, 1, "frontmatter", f"{kind} without a real description")
            if fname and "Use when" not in desc:
                add("FAIL", rel, 1, "frontmatter", "description lacks a 'Use when' clause")


def run_sql(duckdb, preamble, sql, cwd):
    script = preamble + "\n" + sql + "\n"
    r = subprocess.run([duckdb, "-unsigned", "-bail", ":memory:"], input=script, cwd=cwd,
                       capture_output=True, text=True, timeout=600)
    err = (r.stderr or "") + ("" if r.returncode == 0 else r.stdout[-2000:])
    failed = r.returncode != 0 or re.search(r"^(Error|[A-Za-z ]+ Error):", r.stderr or "", re.M)
    lines = [l for l in err.splitlines() if re.search(r"Error|error", l)]
    return (not failed), (lines[0] if lines else (err.strip().splitlines() or [""])[-1]).strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("files", nargs="*")
    ap.add_argument("--live", action="store_true", help="also run blocks marked -- requires: secret")
    ap.add_argument("--out", default=os.path.join(REPO_ROOT, "build", "doc-snippets.tsv"))
    a = ap.parse_args()

    duckdb = env("DUCKDB", os.path.join(REPO_ROOT, "build", "release", "duckdb"))
    ext = env("ERPL_EDI_EXTENSION", os.path.join(REPO_ROOT, "build", "release", "extension", "erpl_edi",
                                                 "erpl_edi.duckdb_extension"))
    for p in (duckdb, ext):
        if not os.path.exists(p):
            print(f"missing {p}: build first (GEN=ninja make release)", file=sys.stderr)
            return 2
    preamble = f"LOAD '{ext}'; LOAD json;"  # json: autoloaded by a standard DuckDB, not by a debug shell
    live_preamble = preamble
    # live blocks get their secrets from the environment of the caller (P5+)

    names = subprocess.run([duckdb, "-unsigned", "-csv", "-noheader", ":memory:"],
                           input=preamble + "\nSELECT DISTINCT function_name FROM duckdb_functions() WHERE regexp_matches(function_name, "
                                            "'^(read_|document_|pdf_|xades_|edi_|erpl_edi_|invoice_to_|invoic02_)') "
                                            "UNION SELECT type_name FROM duckdb_types() WHERE type_name LIKE 'edi_%';\n",
                           capture_output=True, text=True).stdout.split()
    settings = subprocess.run([duckdb, "-unsigned", "-csv", "-noheader", ":memory:"],
                              input=preamble + "\nSELECT name FROM duckdb_settings() WHERE name LIKE 'erpl_%';\n",
                              capture_output=True, text=True).stdout.split()
    allowed = {l.split("\t")[0] for l in keyed("allowed_names.txt")}
    known = set(names) | set(settings) | allowed
    skills, commands = plugin_names("skills", ""), plugin_names("commands", ".md")
    if not names:
        print("could not list the extension's functions", file=sys.stderr)
        return 2

    synopsis, expected = keyed("synopsis.txt"), keyed("expected_errors.txt")
    null_ok = keyed("null_results.txt")  # "file<TAB>first SQL line": blocks meant to return NULLs
    empty_ok = keyed("empty_results.txt")  # same format: blocks meant to return no rows
    files = a.files or default_files()
    rows, counts = [], {}

    def add(status, f, line, sql, detail=""):
        counts[status] = counts.get(status, 0) + 1
        rows.append((status, f, str(line), sql[:120], detail[:300]))

    # One scratch directory for the whole run, files in path order: a guide can use what an
    # earlier one wrote (guide 4 sends the file guide 3 built), as a reader following them would.
    work = tempfile.mkdtemp(prefix="edi-docs-")
    subprocess.run(["bash", os.path.join(SUPPORT_DIR, "fixtures.sh"), work], check=True, cwd=REPO_ROOT)
    for f in files:
        text = open(os.path.join(REPO_ROOT, f), encoding="utf-8").read()
        spans = " ".join(CODE_SPAN_RE.findall(text)) + " " + " ".join(b for b, _ in sql_blocks(text))
        for ref in set(NAME_RE.findall(spans) + SETTING_RE.findall(spans)):
            if ref not in known:
                add("FAIL", f, 0, ref, f"unknown function or setting name {ref}")
        for block, line in sql_blocks(text):
            for ref in FIXTURE_RE.findall(block):
                add("FAIL", f, line, ref, "doc SQL may only read committed test data (test/data/committed, xsd_mutants, hostile, edge, edi_edge, debris, assets, ksef, xades); fetched fixtures are not there for readers")
        for ref in set(SKILL_RE.findall(text)):
            if ref not in skills and ref not in allowed:
                add("FAIL", f, 0, ref, f"unknown plugin skill {ref}")
        for ref in set(COMMAND_RE.findall(text)):
            if ref not in commands and f"/erpl-edi:{ref}" not in allowed:
                add("FAIL", f, 0, ref, f"unknown plugin command /erpl-edi:{ref}")
        # The page runs once, as one script, its blocks in order with a marker before each:
        # a block that changes something outside (sends an IDoc to SAP) runs exactly once.
        runnable, any_live = [], False
        for block, line in sql_blocks(text):
            key = f"{f}\t{first_line(block)}"
            if IDOC_INSTALL in block and os.path.isdir(IDOC_EXT_DIR):
                block = block.replace(IDOC_INSTALL, f"SET extension_directory = '{IDOC_EXT_DIR}'; LOAD erpl_idoc;")
            if key in synopsis:
                add("SYNOPSIS", f, line, first_line(block))
            elif NETWORK_RE.search(block):
                add("SKIP-NETWORK", f, line, first_line(block))
            elif IDOC_REVERSE_RE.search(block) and not IDOC_R1_EXT_DIR:
                add("SKIP-IDOC-R1", f, line, first_line(block), "needs erpl_idoc with R1/R2 (ERPL_EDI_IDOC_R1_EXT_DIR)")
            elif (LIVE_RE.search(block) or any_live) and not a.live:
                any_live = True
                add("LIVE-SKIP", f, line, first_line(block))
            else:
                any_live = any_live or bool(LIVE_RE.search(block))
                runnable.append((block, line, key))
        page_preamble = live_preamble if any_live else preamble
        checked = [r for r in runnable if r[2] not in expected]
        script = "\n".join(f".print '@@BLOCK {i}'\n{b}" for i, (b, _, _) in enumerate(checked))
        # -csv with an explicit NULL marker, so a result that is nothing but NULLs is visible
        r = subprocess.run([duckdb, "-unsigned", "-bail", "-csv", "-nullvalue", "@@NULL@@", ":memory:"],
                           input=page_preamble + "\n" + script + "\n",
                           cwd=work, capture_output=True, text=True, timeout=1800)
        reached = [int(m) for m in re.findall(r"^@@BLOCK (\d+)$", r.stdout, re.M)]
        failed = r.returncode != 0 or re.search(r"^(Error|[A-Za-z ]+ Error):", r.stderr or "", re.M)
        last = reached[-1] if reached else -1
        err_lines = [l for l in (r.stderr or "").splitlines() if re.search(r"Error|error", l)]
        segments = re.split(r"^@@BLOCK \d+$", r.stdout, flags=re.M)[1:]
        for i, (b, line, key) in enumerate(checked):
            lines = [l for l in (segments[i] if i < len(segments) else "").splitlines() if l.strip()]
            result_rows = lines[1:]  # the first line is the CSV header
            all_null = result_rows and all(set(l.split(",")) == {"@@NULL@@"} for l in result_rows)
            if (not failed or i < last) and lines and not result_rows and key not in empty_ok:
                # A header and no rows: a wrong filter or path usually; blocks meant to return nothing
                # (a check that lists violations) are listed in empty_results.txt.
                add("FAIL", f, line, first_line(b), "the query returns no rows (wrong filter or path?)")
            elif (not failed or i < last) and all_null and key not in null_ok:
                # A doc query whose rows are all NULL almost always reads a wrong path or key.
                add("FAIL", f, line, first_line(b), "every value in the result is NULL (wrong path or key?)")
            elif not failed or i < last:
                add("PASS", f, line, first_line(b))
            elif i == last:
                add("FAIL", f, line, first_line(b), err_lines[0] if err_lines else (r.stderr or "").strip()[-300:])
            else:
                add("BLOCKED", f, line, first_line(b), "not run: an earlier block on the page failed")
        # an expected error runs on its own, after the blocks before it
        for b, line, key in runnable:
            if key in expected:
                before = [c for c in checked if c[1] < line]
                ok, detail = run_sql(duckdb, page_preamble, "\n".join([c[0] for c in before] + [b]), work)
                add("EXPECTED-ERROR" if not ok else "FAIL", f, line, first_line(b),
                    detail if not ok else "expected an error but the block passed")

    if not a.files:
        check_plugin(add)
        check_rule_reference(add)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", encoding="utf-8") as o:
        for r in rows:
            o.write("\t".join(c.replace("\t", " ").replace("\n", " ") for c in r) + "\n")
    for r in rows:
        if r[0] in ("FAIL", "BLOCKED"):
            print("FAIL\t" + "\t".join(r[1:]))
    order = ["PASS", "FAIL", "BLOCKED", "LIVE-SKIP", "EXPECTED-ERROR", "SYNOPSIS", "SKIP-NETWORK", "SKIP-IDOC-R1"]
    print("check_doc_snippets: " + ", ".join(f"{counts.get(s, 0)} {s}" for s in order) + f"  [report: {a.out}]")
    return 1 if counts.get("FAIL") or counts.get("BLOCKED") else 0


# Every rule a user can meet is documented: a rule id written in src/ (as "family.name" or
# [family.name]) must appear in the errors guide or, for xsd.*, in the validation guide.
RULE_RE = re.compile(r'["\[]((?:read|detect|xml|pdf|limit|map|xsd|validate|llm)\.[a-z_]+)["\]]'
                     r"|'((?:invoice|mapping|encode)\.(?!pdf|xml|csv)[a-z_0-9]+)'")  # the second: rejection codes in the IDoc macros
RULE_DOCS = ["docs/guides/03-errors.md", "docs/guides/02-validation.md"]


def check_rule_reference(add):
    rules = {}
    for root, _, names in os.walk(os.path.join(REPO_ROOT, "src")):
        for n in names:
            if not n.endswith((".cpp", ".hpp")) or n.startswith("edi_xsd_gen_"):
                continue
            path = os.path.join(root, n)
            with open(path, encoding="utf-8") as fh:
                for i, line in enumerate(fh, 1):
                    for m in RULE_RE.finditer(line):
                        rules.setdefault(m.group(1) or m.group(2), (os.path.relpath(path, REPO_ROOT), i))
    documented = ""
    for d in RULE_DOCS:
        with open(os.path.join(REPO_ROOT, d), encoding="utf-8") as fh:
            documented += fh.read()
    for rule, (path, line) in sorted(rules.items()):
        if f"`{rule}`" not in documented:
            add("FAIL", path, line, rule, "rule is not documented in docs/guides/03-errors.md")


if __name__ == "__main__":
    sys.exit(main())

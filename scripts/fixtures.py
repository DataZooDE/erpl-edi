#!/usr/bin/env python3
"""Fixtures from the web, pinned by commit SHA and SHA-256 (test/data/MANIFEST.toml).

  fixtures.py fetch     download every mode=fetch file into test/data/external/ (cached)
  fixtures.py commit    (maintainers) download mode=commit files into test/data/committed/
  fixtures.py verify    check the SHA-256 of every file present; exit 1 on any mismatch,
                        and on any missing file when ERPL_EDI_REQUIRE_FIXTURES=1

An entry with `synthetic = true` has no url: it was made for erpl_edi and lives in git only.
An entry with `fill` is a template with placeholders: `commit` checks the download against
`template_sha256`, fills it (FILLS) and checks the result against `sha256`.

Standard library only. Run with: uv run --no-project scripts/fixtures.py <cmd>
"""
import hashlib, os, pathlib, re, sys, tomllib, urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent
DATA = ROOT / "test" / "data"


def load():
    m = tomllib.loads((DATA / "MANIFEST.toml").read_text())
    return m["source"], m["file"]


def target(sources, f):
    base = "committed" if sources[f["source"]]["mode"] == "commit" else "external"
    return DATA / base / f["source"] / f["path"]


def fill_ksef(data):
    """The KSeF client FA(3) templates (MIT) with their #placeholders# replaced by valid test values."""
    t = data.decode("utf-8")
    for k, v in [("#nip#", "1111111111"), ("#supplier_nip#", "1111111111"), ("#buyer_nip#", "2222222222"),
                 ("#nipOdbiorca#", "2222222222"), ("#selfInvocingNip#", "3333333333"), ("#invoice_number#", "1"),
                 ("#invoicing_date#", "2026-01-15"), ("#issue_date#", "2026-01-15"), ("#due_date#", "2026-02-15"),
                 ("#idWewnetrzne#", "1111111111-00001"), ("#iban#", "PL61109010140000071219812874")]:
        t = t.replace(k, v)
    t = t.replace("#subject3IdentifierValue#", "<NIP>4444444444</NIP>")
    t = re.sub(r"\s*<IDWew>#idwew\d_podmiot3#</IDWew>", "", t)
    t = re.sub(r"#[a-z0-9_]*nip[a-z0-9_]*#", "5555555555", t, flags=re.I)
    return t.encode("utf-8")


FILLS = {"ksef": fill_ksef}


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def download(f, dest):
    if f.get("synthetic"):  # made for erpl_edi, no upstream: it lives in git only
        sys.exit(f"{dest} is synthetic and has no download: restore it from git")
    data = urllib.request.urlopen(f["url"], timeout=120).read()
    if "fill" in f:
        got = hashlib.sha256(data).hexdigest()
        if got != f["template_sha256"]:
            sys.exit(f"SHA-256 mismatch for template {f['url']}: expected {f['template_sha256']}, got {got}")
        data = FILLS[f["fill"]](data)
    got = hashlib.sha256(data).hexdigest()
    if got != f["sha256"]:
        sys.exit(f"SHA-256 mismatch for {f['url']}: expected {f['sha256']}, got {got}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(dest.suffix + ".part")
    tmp.write_bytes(data)
    tmp.replace(dest)


def main(cmd):
    sources, files = load()
    if cmd in ("fetch", "commit"):
        mode = "fetch" if cmd == "fetch" else "commit"
        n = 0
        for f in files:
            if sources[f["source"]]["mode"] != mode:
                continue
            dest = target(sources, f)
            if dest.exists() and sha(dest) == f["sha256"]:
                continue
            download(f, dest)
            n += 1
        print(f"{cmd}: {n} downloaded")
        return 0
    if cmd == "verify":
        require = os.environ.get("ERPL_EDI_REQUIRE_FIXTURES") == "1"
        bad, missing = [], []
        for f in files:
            dest = target(sources, f)
            if not dest.exists():
                missing.append(dest)
            elif sha(dest) != f["sha256"]:
                bad.append(dest)
        for p in bad:
            print(f"MISMATCH {p.relative_to(ROOT)}")
        print(f"verify: {len(files) - len(bad) - len(missing)} ok, {len(bad)} mismatched, {len(missing)} missing")
        if missing and require:
            for p in missing[:20]:
                print(f"MISSING {p.relative_to(ROOT)}")
        return 1 if bad or (missing and require) else 0
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else ""))

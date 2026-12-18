# /// script
# requires-python = ">=3.10"
# dependencies = ["duckdb==2.0.1"]
# ///
"""Live pilot run of the LLM extraction (ADR 0010, "Measurement") over the TUNING derivatives, or with --held over
the held-back groups (the owner's go for the held-back run, 2026-12-18).

    uv run --script scripts/llm_pilot.py --plan                       # print the plan, send nothing
    OPENAI_API_KEY=… uv run --script scripts/llm_pilot.py --send      # provider openai, model gpt-6.1-terra
    GEMINI_API_KEY=… uv run --script scripts/llm_pilot.py --send --provider gemini   # the release's Gemini model

What is sent: for each tuning group with truth (build/llm-pilot/truth, scripts/llm_truth.py), at most
--max-per-group originals (seeded choice), as their derivatives (build/llm-pilot/derived, scripts/llm_derive.py):
stripped with llm_input 'pdf' and 'images', scan with 'images'; each --runs times (run-to-run agreement). A file is
sent only if split_v1.csv lists its SHA-256 as `tuning` and the bytes on disk have that SHA-256: held-back files are
never sent without --held. With --held: the held-back originals with truth (build/llm-pilot/truth-held) and their
derivatives from build/llm-pilot/derived-held/derived.csv (scripts/llm_derive.py --part held; never listed in
split_v1.csv), sent only if the source is a held-back original of split_v1.csv, the file lies in derived-held, and
its bytes have the SHA-256 derived.csv gives.

How: read_invoice(file, llm := 'fallback', llm_input, llm_model, llm_concurrency := 4, ignore_errors := true), one
file per call, --workers calls at once (4: the provider sees at most four requests in flight, as with
llm_concurrency 4 over a list). The secret is `TYPE datazoo_ai, PROVIDER env` (DuckDB reads the provider's key
variable at CREATE; it is never printed or written here), scoped to a loopback relay of this script that forwards
each request unchanged to the provider's fixed https origin. The relay counts every request (retries included),
records status, latency and token usage per file, and enforces the budget: at most --cap requests for the whole
task (also across invocations: the count is kept in build/llm-pilot/budget.json), none after the first
insufficient_quota, 401 or 403 (then it answers 599 itself, which the extension does not retry). Only the other
provider's key variable is removed from this process's environment, so nothing can reach it.

Outputs: build/llm-pilot/<run-id>/results.jsonl (one record per read: the row's invoice columns, warnings,
extraction, error, latency, the HTTP requests with status, latency and tokens), raw/ (the provider's response bodies,
the key scrubbed), plan.json. Not test/data/llm/recordings: pilot outputs are not CI recordings.
"""
import argparse
import csv
import datetime
import hashlib
import http.client
import http.server
import json
import os
import ssl
import sys
import threading
import time

import duckdb

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from llm_private import refuse_in_git_work_tree  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
EXT = os.path.join(ROOT, "build/release/extension/erpl_edi/erpl_edi.duckdb_extension")
PROVIDERS = {
    "openai": {"env": "OPENAI_API_KEY", "origin": "api.openai.com", "model": "gpt-6.1-terra",
               "auth": "authorization"},
    "gemini": {"env": "GEMINI_API_KEY", "origin": "generativelanguage.googleapis.com", "model": None,
               "auth": "x-goog-api-key"},
}
COMBOS = [("stripped", "pdf"), ("stripped", "images"), ("scan", "images")]
SEED = 20261217
MAX_BODY = 32 * 1024 * 1024
BUDGET_FILE = os.path.join(ROOT, "build/llm-pilot/budget.json")


def sha256_file(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


class Budget:
    """Requests sent upstream, across invocations (build/llm-pilot/budget.json), and the stop flag."""

    def __init__(self, cap, path=BUDGET_FILE):
        self.cap, self.lock, self.path = cap, threading.Lock(), path
        self.used = json.load(open(path)).get("requests", 0) if os.path.exists(path) else 0
        self.stop_reason = None

    def take(self):
        with self.lock:
            if self.stop_reason or self.used >= self.cap:
                self.stop_reason = self.stop_reason or f"request cap {self.cap} reached"
                return False
            self.used += 1
            os.makedirs(os.path.dirname(self.path), exist_ok=True)
            with open(self.path, "w") as f:
                json.dump({"requests": self.used, "cap": self.cap}, f)
            return True

    def stop(self, reason):
        with self.lock:
            self.stop_reason = self.stop_reason or reason


def usage_of(provider, body):
    try:
        d = json.loads(body)
    except ValueError:
        return {}
    if provider == "openai":
        u = d.get("usage") or {}
        return {"input": u.get("input_tokens") or u.get("prompt_tokens"),
                "output": u.get("output_tokens") or u.get("completion_tokens"),
                "total": u.get("total_tokens"),
                "reasoning": (u.get("output_tokens_details") or {}).get("reasoning_tokens"),
                "model": d.get("model")}
    u = d.get("usageMetadata") or {}
    return {"input": u.get("promptTokenCount"), "output": u.get("candidatesTokenCount"),
            "total": u.get("totalTokenCount"), "reasoning": u.get("thoughtsTokenCount"), "model": d.get("modelVersion")}


def error_code_of(body):
    try:
        e = json.loads(body).get("error") or {}
    except (ValueError, AttributeError):
        return None
    if isinstance(e, dict):
        return e.get("code") if isinstance(e.get("code"), str) else e.get("type") or e.get("status")
    return str(e)[:60]


def make_relay(provider, budget, scrub, upstream):
    """A loopback HTTP relay to the provider's https origin; one per worker so requests map to the file read.
    With srv.canned set (a list, --rescore) it sends nothing: it answers each request with the next stored
    (status, body) of the file being read, and 599 when they are used up."""
    spec = PROVIDERS[provider]
    ctx = ssl.create_default_context()

    class Relay(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *a):
            pass

        def answer(self, status, body, ctype="application/json", extra=None):
            self.send_response(status)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            for k, v in (extra or {}).items():
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            n = int(self.headers.get("Content-Length") or 0)
            body = self.rfile.read(n)
            rec = self.server.log
            if self.server.canned is not None:
                if not self.server.canned:
                    rec.append({"status": 599, "refused": "rescore: no stored answer left"})
                    return self.answer(599, json.dumps({"error": {"code": "pilot.rescore",
                                                                  "message": "no stored answer left"}}).encode())
                status, data = self.server.canned.pop(0)
                rec.append({"status": status, "latency_s": 0.0, "usage": {}, "error_code": None, "canned": True,
                            "body": data.decode("utf-8", errors="replace")})
                return self.answer(status, data)
            if not budget.take():
                rec.append({"status": 599, "refused": budget.stop_reason})
                return self.answer(599, json.dumps({"error": {"code": "pilot.budget",
                                                              "message": budget.stop_reason}}).encode())
            headers = {"Content-Type": self.headers.get("Content-Type", "application/json"),
                       "Accept-Encoding": "identity", "Content-Length": str(len(body))}
            auth = self.headers.get(spec["auth"])
            if auth:
                headers[spec["auth"]] = auth
            t0 = time.monotonic()
            try:
                if upstream:
                    host, port = upstream
                    conn = http.client.HTTPConnection(host, port, timeout=600)
                else:
                    conn = http.client.HTTPSConnection(spec["origin"], 443, timeout=600, context=ctx)
                conn.request("POST", self.path, body=body, headers=headers)
                resp = conn.getresponse()
                data = resp.read(MAX_BODY + 1)
                status, ctype, retry = resp.status, resp.getheader("Content-Type", "application/json"), \
                    resp.getheader("Retry-After")
                conn.close()
            except OSError as e:
                rec.append({"status": None, "latency_s": time.monotonic() - t0, "error": type(e).__name__})
                return self.answer(502, json.dumps({"error": {"code": "relay", "message": type(e).__name__}}).encode())
            dt = time.monotonic() - t0
            text = data.decode("utf-8", errors="replace")
            code = error_code_of(text) if status != 200 else None
            rec.append({"status": status, "latency_s": round(dt, 3), "usage": usage_of(provider, text) if status == 200
                        else {}, "error_code": code, "body": scrub(text)})
            if status in (401, 403):
                budget.stop(f"HTTP {status} ({code}): authentication")
            if status == 429 and code in ("insufficient_quota", "billing_hard_limit_reached"):
                budget.stop(f"HTTP 429 ({code}): quota")
            if provider == "gemini" and status == 429 and "spend" in text.lower():
                budget.stop("HTTP 429: spending cap")
            extra = {"Retry-After": retry} if retry else None
            self.answer(status, data, ctype, extra)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Relay)
    srv.log = []
    srv.canned = None
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def load_stored(d):
    """tag -> [(status, body bytes)] of the run in folder d, in the order the requests were sent."""
    out = {}
    with open(os.path.join(d, "results.jsonl"), encoding="utf-8") as f:
        for line in f:
            r = json.loads(line)
            tag = f"{r['derivative']}-{r['mode']}-run{r['run']}-{r['source_sha256'][:16]}"
            answers = []
            for i, q in enumerate(r["requests"]):
                path = os.path.join(d, "raw", f"{tag}-{i}.json")
                if os.path.isfile(path):
                    with open(path, "rb") as b:
                        answers.append((q["status"], b.read()))
                elif q.get("refused"):  # refused by the budget: the relay's answer then
                    answers.append((599, json.dumps({"error": {"code": "pilot.budget",
                                                               "message": q["refused"]}}).encode()))
                else:  # a transport error: no status, the relay answered 502
                    answers.append((502, json.dumps({"error": {"code": "relay",
                                                               "message": q.get("error") or "OSError"}}).encode()))
            out[tag] = answers
    return out


def json_safe(v):
    return json.loads(json.dumps(v, default=str))


def plan_files(a):
    with open(os.path.join(ROOT, a.split), newline="", encoding="utf-8") as f:
        split = list(csv.DictReader(f))
    by_sha = {r["sha256"]: r for r in split}
    part = "held" if a.held else "tuning"
    truth_dir = os.path.join(ROOT, a.truth)
    with open(os.path.join(truth_dir, "truth.csv"), newline="", encoding="utf-8") as f:
        has_truth = {r["sha256"] for r in csv.DictReader(f)}
    originals = [r for r in split if r["derivative"] == "original" and r["split"] == part
                 and r["sha256"] in has_truth]
    derivatives = split
    held_dir = os.path.join(ROOT, "build/llm-pilot/derived-held")
    if a.held:  # held-back derivatives are never in split_v1.csv
        with open(os.path.join(held_dir, "derived.csv"), newline="", encoding="utf-8") as f:
            derivatives = list(csv.DictReader(f))
    groups = {}
    for r in originals:
        groups.setdefault(r["group"], []).append(r)
    chosen = []
    for g in sorted(groups):
        chosen += seeded_pick(groups[g], a.max_per_group)
    jobs = []
    only = {tuple(x.split(":")) for x in a.only.split(",")} if a.only else None
    for der, mode in COMBOS:
        if only and (der, mode) not in only:
            continue
        for o in chosen:
            d = [r for r in derivatives if r["source_sha256"] == o["sha256"] and r["derivative"] == der]
            if not d:
                print(f"SKIP no {der} derivative of {o['path']}")
                continue
            d = d[0]
            jobs.append({"derivative": der, "mode": mode, "sha256": d["sha256"], "derived_path": d["path"],
                         "source_sha256": o["sha256"], "group": o["group"], "path": o["path"]})
    # the guard: tuning only (held: a held-back source, a file in derived-held), bytes as listed
    for j in jobs:
        p = os.path.join(ROOT, j["derived_path"])
        if a.held:
            src = by_sha.get(j["source_sha256"])
            if src is None or src["split"] != "held" or src["derivative"] != "original" or \
                    os.path.dirname(os.path.dirname(os.path.realpath(p))) != os.path.realpath(held_dir):
                raise SystemExit(f"FAIL {j['derived_path']} is not a derivative of a held-back original: refused")
        else:
            row = by_sha.get(j["sha256"])
            if row is None or row["split"] != "tuning":
                raise SystemExit(f"FAIL {j['derived_path']} is not a tuning file of split_v1.csv: refused")
        if not os.path.isfile(p) or sha256_file(p) != j["sha256"]:
            raise SystemExit(f"FAIL {j['derived_path']}: missing or not the bytes split_v1.csv lists")
    return jobs, len(groups), len(originals), len(chosen)


def seeded_pick(rows, n):
    """At most n rows: those with the smallest SHA-256 over "SEED:<file sha256>" (a fixed, reproducible choice)."""
    return sorted(rows, key=lambda r: hashlib.sha256(f"{SEED}:{r['sha256']}".encode()).hexdigest())[:n]


def acceptance_jobs(adir, max_per_group):
    """The acceptance run (ADR 0010, "Acceptance"): the owner's PDFs, listed in <adir>/files.csv (path, sha256,
    group = the seller; a relative path is read against adir), sent whole with llm_input 'pdf'. The folder and every
    file must lie outside every git work tree (never recorded, never committed), each file's bytes must have the
    listed SHA-256, no file twice; at most max_per_group files per group (seeded_pick, as for the pilot)."""
    if max_per_group < 1:
        raise SystemExit("FAIL --max-per-group must be at least 1")
    adir = refuse_in_git_work_tree(adir, "the acceptance folder")
    listing = os.path.join(adir, "files.csv")
    if not os.path.isfile(listing):
        raise SystemExit(f"FAIL {listing}: no files.csv (path, sha256, group) in the acceptance folder")
    with open(listing, newline="", encoding="utf-8") as f:
        reader = csv.DictReader(f)
        if not {"path", "sha256", "group"} <= set(reader.fieldnames or ()):
            raise SystemExit(f"FAIL {listing}: needs the columns path, sha256, group")
        rows = list(reader)
    groups, seen = {}, set()
    for r in rows:
        p = refuse_in_git_work_tree(os.path.join(adir, r["path"]), "an owner file")
        if not r["group"]:
            raise SystemExit(f"FAIL {r['path']}: no group (the seller) in files.csv: refused")
        if r["sha256"] in seen:
            raise SystemExit(f"FAIL {r['path']}: listed twice (SHA-256 {r['sha256'][:12]}): refused")
        seen.add(r["sha256"])
        if not os.path.isfile(p) or sha256_file(p) != r["sha256"]:
            raise SystemExit(f"FAIL {r['path']}: missing or not the bytes whose SHA-256 files.csv lists: refused")
        groups.setdefault(r["group"], []).append(dict(r, path=p))
    jobs = []
    for g in sorted(groups):
        for r in seeded_pick(groups[g], max_per_group):
            jobs.append({"derivative": "original", "mode": "pdf", "sha256": r["sha256"], "derived_path": r["path"],
                         "source_sha256": r["sha256"], "group": g, "path": r["path"]})
    return jobs, len(groups), len(rows)


def run_dir(acceptance, rid):
    """Where a run is written: build/llm-pilot/RUN_ID, or with --acceptance DIR/runs/RUN_ID, which must stay in DIR
    and outside every git work tree. The run id is a plain name."""
    if not rid or rid in (".", "..") or os.path.basename(rid) != rid or os.sep in rid or "/" in rid:
        raise SystemExit(f"FAIL run id {rid!r}: a plain name (no path)")
    if not acceptance:
        return os.path.join(ROOT, "build/llm-pilot", rid)
    adir = os.path.realpath(acceptance)
    out = refuse_in_git_work_tree(os.path.join(adir, "runs", rid), "the acceptance results")
    if os.path.commonpath([out, adir]) != adir:
        raise SystemExit(f"FAIL {out}: the acceptance results must stay in {adir}: refused")
    return os.path.join(adir, "runs", rid)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--provider", choices=sorted(PROVIDERS), default="openai")
    ap.add_argument("--model", help="llm_model (default: openai gpt-6.1-terra; gemini: the release's default)")
    ap.add_argument("--extension", default=EXT)
    ap.add_argument("--runs", type=int, default=2)
    ap.add_argument("--cap", type=int, default=400, help="hard cap of upstream requests for the whole task")
    ap.add_argument("--max-per-group", type=int, default=4)
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--only", help="comma list of derivative:mode to run (default: all three)")
    ap.add_argument("--split", default="test/data/llm/split_v1.csv")
    ap.add_argument("--truth", help="default build/llm-pilot/truth, with --held build/llm-pilot/truth-held")
    ap.add_argument("--held", action="store_true", help="the held-back groups instead of the tuning ones")
    ap.add_argument("--acceptance", metavar="DIR",
                    help="the owner's files listed in DIR/files.csv (outside every git work tree); results in "
                         "DIR/runs/RUN_ID; score them with llm_score.py --acceptance DIR; with --rescore the stored run is "
                         "read from DIR/runs too")
    ap.add_argument("--run-id", default=datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    ap.add_argument("--rescore", metavar="RUN_ID",
                    help="send nothing: read the files of build/llm-pilot/RUN_ID (with --acceptance DIR/runs/RUN_ID) again with --extension, answering "
                         "each request with that run's stored answer (its files, runs and model); to measure a change "
                         "of the confidence or mapping code without new requests")
    ap.add_argument("--upstream", help=argparse.SUPPRESS)  # host:port of a loopback replay, for the offline self-test
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--plan", action="store_true", help="print the plan and send nothing")
    g.add_argument("--send", action="store_true", help="send (counts against --cap)")
    a = ap.parse_args()
    a.truth = a.truth or ("build/llm-pilot/truth-held" if a.held else "build/llm-pilot/truth")
    if a.rescore and a.rescore == a.run_id:
        raise SystemExit("FAIL --run-id equals --rescore: the re-read would overwrite the stored answers")
    if a.held and a.rescore:
        raise SystemExit("FAIL --rescore takes the files of the stored run; leave out --held")
    if a.held and a.acceptance:
        raise SystemExit("FAIL --held or --acceptance, not both")
    if a.acceptance:
        a.acceptance = os.path.realpath(a.acceptance)
    spec = PROVIDERS[a.provider]
    model = a.model or spec["model"]
    for other, s in PROVIDERS.items():  # nothing may reach a provider that was not asked for
        if other != a.provider:
            os.environ.pop(s["env"], None)
    if a.acceptance:
        jobs, n_groups, n_orig = acceptance_jobs(a.acceptance, a.max_per_group)
        n_chosen = len(jobs)
    else:
        jobs, n_groups, n_orig, n_chosen = plan_files(a)
    stored = stored_rows = None
    if a.rescore:
        if a.model:
            raise SystemExit("FAIL --rescore uses the stored run's model; leave out --model")
        sd = run_dir(a.acceptance, a.rescore)  # DIR/runs for an acceptance run
        stored = load_stored(sd)
        with open(os.path.join(sd, "results.jsonl"), encoding="utf-8") as f:
            stored_rows = {f"{r['derivative']}-{r['mode']}-run{r['run']}-{r['source_sha256'][:16]}":
                           {"prompt_version": (r.get("extraction") or {}).get("prompt_version")}
                           for r in map(json.loads, f)}
        with open(os.path.join(sd, "plan.json")) as f:
            old = json.load(f)
        if old["provider"] != a.provider:
            raise SystemExit(f"FAIL --rescore {a.rescore} is a {old['provider']} run")
        jobs, a.runs = old["jobs"], old["runs"]
        # the model the answers came from: a run planned with the release default names it only in its rows, and
        # the default of --extension may be another one
        with open(os.path.join(sd, "results.jsonl"), encoding="utf-8") as f:
            models = {json.loads(line).get("model") for line in f} - {None}  # an error row names none
        if len(models) != 1:
            raise SystemExit(f"FAIL --rescore {a.rescore}: its rows name the models {sorted(models)}")
        model = models.pop()
        a.cap = 10 ** 9  # nothing is sent
    if a.only:
        keep = {tuple(x.split(":")) for x in a.only.split(",")}
        jobs = [j for j in jobs if (j["derivative"], j["mode"]) in keep]
    # the offline self-test against a loopback replay keeps its own count
    budget = Budget(a.cap, BUDGET_FILE.replace(".json", "-replay.json") if a.upstream or stored else BUDGET_FILE)
    planned = len(jobs) * a.runs
    print(f"plan: provider {a.provider}, model {model or '(release default)'}; {'acceptance' if a.acceptance else 'held-back' if a.held else 'tuning'} groups {n_groups}, "
          f"originals {n_orig}, sent {n_chosen} (at most {a.max_per_group} per group)")
    for der, mode in sorted({(j["derivative"], j["mode"]) for j in jobs}):
        n = sum(1 for j in jobs if (j["derivative"], j["mode"]) == (der, mode))
        if n:
            print(f"  {der:8} x llm_input {mode!r:9}: {n} files x {a.runs} runs = {n * a.runs} requests")
    print(f"  total {planned} requests planned (+ provider retries); budget used so far {budget.used} of {a.cap}")
    if budget.used + planned > a.cap:
        raise SystemExit(f"FAIL the plan ({planned}) does not fit the remaining budget ({a.cap - budget.used})")
    if a.plan:
        return
    if stored is not None:
        os.environ[spec["env"]] = "rescore-sends-nothing"  # the secret needs a value; the relay never forwards
    key = os.environ.get(spec["env"], "")
    if not key:
        raise SystemExit(f"FAIL {spec['env']} is not set")

    def scrub(s):
        return str(s).replace(key, "***")

    out = run_dir(a.acceptance, a.run_id)
    os.makedirs(os.path.join(out, "raw"), exist_ok=True)
    with open(os.path.join(out, "plan.json"), "w") as f:
        json.dump({"provider": a.provider, "model": model, "runs": a.runs, "jobs": jobs, "cap": a.cap,
                   "extension": a.extension, "extension_sha256": sha256_file(a.extension)}, f, indent=1)
    upstream = None
    if a.upstream:
        h, p = a.upstream.rsplit(":", 1)
        if h != "127.0.0.1":
            raise SystemExit("--upstream is for a loopback replay only")
        upstream = (h, int(p))
    lock = threading.Lock()
    mismatched = []  # --rescore: reads that sent other requests than the stored run
    results = open(os.path.join(out, "results.jsonl"), "a", encoding="utf-8")
    queue = [(run, j) for run in range(1, a.runs + 1) for j in jobs]
    qlock = threading.Lock()

    def worker(wid):
        relay = make_relay(a.provider, budget, scrub, upstream)
        con = duckdb.connect(config={"allow_unsigned_extensions": "true", "allow_persistent_secrets": "false"})
        try:
            con.execute(f"LOAD '{a.extension}'")
        except Exception as e:  # noqa: BLE001 - a worker that cannot load must stop the run, not vanish
            budget.stop("LOAD failed (the file must keep the name erpl_edi.duckdb_extension): " + scrub(e))
            return
        try:
            con.execute(f"CREATE TEMPORARY SECRET pilot (TYPE datazoo_ai, PROVIDER env, SERVICE '{a.provider}', "
                        f"SCOPE 'http://127.0.0.1:{relay.server_address[1]}')")
        except Exception as e:  # noqa: BLE001 - never echo more than the scrubbed message
            budget.stop("CREATE SECRET failed: " + scrub(e))
            return
        while True:
            with qlock:
                if not queue or budget.stop_reason:
                    break
                run, j = queue.pop(0)
            relay.log = []
            tag = f"{j['derivative']}-{j['mode']}-run{run}-{j['source_sha256'][:16]}"
            if stored is not None:
                relay.canned = list(stored.get(tag, []))
            args = [os.path.join(ROOT, j["derived_path"]), j["mode"]]
            model_sql = ", llm_model := ?" if model else ""
            if model:
                args.append(model)
            t0 = time.monotonic()
            try:
                if a.acceptance and sha256_file(args[0]) != j["sha256"]:  # changed since the plan: never sent
                    raise RuntimeError("the file changed after the plan: not sent")
                cur = con.execute("SELECT * FROM read_invoice(?, llm := 'fallback', llm_secret := 'pilot', "
                                  f"llm_input := ?{model_sql}, llm_concurrency := 4, ignore_errors := true)", args)
                names = [d[0] for d in cur.description]
                row = json_safe(dict(zip(names, cur.fetchone())))
                exc = None
            except Exception as e:  # noqa: BLE001
                row, exc = None, scrub(e)[:300]
            dt = time.monotonic() - t0
            reqs = relay.log
            old_prompt = ((stored_rows or {}).get(tag) or {}).get("prompt_version")
            new_prompt = ((row.get("extraction") or {}).get("prompt_version") if row else None)
            if stored is not None and old_prompt and new_prompt and old_prompt != new_prompt:
                mismatched.append(f"{tag}: prompt {new_prompt}, the stored answers are for {old_prompt}")
            if stored is not None and (relay.canned or any(q.get("refused") for q in reqs)):
                mismatched.append(f"{tag}: {len(relay.canned)} stored answers left, "
                                  f"{sum(1 for q in reqs if q.get('refused'))} requests without one")
            for i, q in enumerate(reqs):
                if "body" in q:
                    with open(os.path.join(out, "raw", f"{tag}-{i}.json"), "w", encoding="utf-8") as f:
                        f.write(q.pop("body"))
            meta = {k: row.get(k) for k in ("status", "error", "warnings", "extraction", "format")} if row else {}
            invoice = {k: v for k, v in (row or {}).items()
                       if k not in ("filename", "warnings", "error", "extraction", "status")} if row else None
            rec = {"provider": a.provider, "model": (meta.get("extraction") or {}).get("model") or model,
                   "run": run, **j, **meta, "invoice": invoice, "exception": exc, "latency_s": round(dt, 3),
                   "requests": reqs}
            with lock:
                results.write(json.dumps(rec, default=str) + "\n")
                results.flush()
                print(scrub(f"[{budget.used:3}] w{wid} run{run} {j['derivative']:8} {j['mode']:6} "
                            f"{j['sha256'][:12] if a.acceptance else j['path'][-60:]}: {meta.get('status') or exc} "
                            f"{(meta.get('error') or {}).get('rule') or ''} {dt:.1f}s "
                            f"http {[q.get('status') for q in reqs]}"), flush=True)
        relay.shutdown()
        con.close()

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(a.workers)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    results.close()
    print(f"done: run {a.run_id}, budget used {budget.used} of {a.cap}"
          + (f"; STOPPED: {budget.stop_reason}" if budget.stop_reason else ""))
    if budget.stop_reason and "cap" not in budget.stop_reason:
        sys.exit(2)
    if mismatched:
        print(f"FAIL --rescore: {len(mismatched)} reads sent other requests than the stored run, e.g. {mismatched[:3]}")
        sys.exit(3)


if __name__ == "__main__":
    main()

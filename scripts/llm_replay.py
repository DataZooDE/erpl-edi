#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10"
# dependencies = []
# ///
"""Loopback LLM provider for CI (ADR 0010, "CI replay"). Stdlib only; runs under `python3 -I`.

Replay (default):
    python3 -I scripts/llm_replay.py --dir test/data/llm [--expect-key KEY] [--port 0]
Record (`make llm-record`, live key, never in CI):
    LLM_RECORD_ALLOW=1 python3 -I scripts/llm_replay.py --dir test/data/llm --record --upstream gemini

Binds 127.0.0.1 (free port unless --port), prints exactly one line `LLM_REPLAY_PORT=<port>` on stdout
and serves until killed. Everything else goes to stderr.

Routes (table ROUTES): Gemini `POST /v1beta/models/<model>:generateContent` (key in `x-goog-api-key`),
OpenAI `POST /v1/chat/completions` and `POST /v1/responses` (key in `Authorization: Bearer`).
Control: `GET /__requests` (the request log), `POST /__reset` (clears log and fault counters).
Nothing else; redirects are never followed.

A request is split into named parts (the document bytes, each text, the response schema, the model,
the other settings, and an "envelope" holding the rest of the canonical JSON with the parts cut out).
Each part has a SHA-256; a document part's hash is the hash of the decoded file bytes, so it equals
`sha256sum file.pdf`. The request key is the SHA-256 of the canonical JSON {provider, parts}.
Answer order in replay: a matching fault (faults/<provider>/*.json, in sequence per key) wins, then
recordings/<provider>/<key>.json, else HTTP 599 naming the parts that differ from the nearest recording.
See test/data/llm/README.md for the file formats.
"""
import argparse
import base64
import binascii
import datetime
import hashlib
import http.client
import http.server
import json
import os
import re
import socket
import ssl
import struct
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

MISS_STATUS = 599              # not retried by the extension: a miss fails the test, never hides
MAX_REQUEST = 64 << 20
MAX_UPSTREAM_RESPONSE = 16 << 20
# Response headers a recording keeps (and replays). Everything else is dropped: request ids, OpenAI's
# openai-organization / openai-project, rate-limit counters, cookies, anything that could identify the account.
ALLOWED_HEADERS = ("content-type", "retry-after")
DOCUMENT_KINDS = {"inline_data", "inline_image", "file_data", "file", "image_url", "input_file", "input_image"}
FAULT_MATCH_KEYS = {"key", "document_sha256", "model", "endpoint"}
HEX64 = re.compile(r"^[0-9a-f]{64}$")


def canonical(value) -> bytes:
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("ascii")


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def hash_json(value) -> str:
    return sha(canonical(value))


def now() -> str:
    return datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="milliseconds")


def eprint(*a):
    print("llm_replay:", *a, file=sys.stderr, flush=True)


# ---------------------------------------------------------------------------------------------- parts

class Parts:
    """Collects part hashes; cut() replaces the hashed subtree by a placeholder in the envelope."""

    def __init__(self):
        self.hashes = {}
        self.documents = []

    def add(self, name, digest, kind=None):
        if name in self.hashes:                       # two schema spellings etc.: keep both, distinctly
            name = f"{name}#{sum(1 for n in self.hashes if n.split('#')[0] == name) + 1}"
        self.hashes[name] = digest
        if kind in DOCUMENT_KINDS:
            self.documents.append(digest)
        return f"<part:{name}>"

    def text(self, name, value, kind=None):
        if isinstance(value, str):
            return self.add(name, sha(value.encode("utf-8", "surrogatepass")), kind)
        return self.add(name, hash_json(value), kind)

    def payload(self, name, value, kind):
        """A base64 payload or a data: URL: hash the decoded bytes; the mime type stays in the envelope."""
        if isinstance(value, str):
            m = re.match(r"^data:([^,;]*)(;[^,]*)?;base64,", value)
            raw = decode_b64(value[m.end():] if m else value)
            if raw is not None:
                ph = self.add(name, sha(raw), kind)
                return (value[:m.end()] + ph) if m else ph
        return self.add(name, hash_json(value), kind)


def decode_b64(s):
    try:
        return base64.b64decode(s, validate=True)
    except (binascii.Error, ValueError):
        return None


def settings(parts, body, handled):
    rest = {k: body[k] for k in sorted(body) if k not in handled}
    if rest:
        parts.add("settings", hash_json(rest))
        for k in rest:
            body[k] = "<part:settings>"


def gemini_parts(match, body, parts):
    model = match["model"]
    parts.text("model", model)
    if not isinstance(body, dict):
        return {"model": model}
    for k in ("systemInstruction", "system_instruction"):
        if k in body:
            body[k] = parts.add("system_instruction", hash_json(body[k]))
    contents = body.get("contents")
    if isinstance(contents, list):
        for i, c in enumerate(contents):
            ps = c.get("parts") if isinstance(c, dict) else None
            if isinstance(ps, list):
                for j, p in enumerate(ps):
                    ps[j] = gemini_part(f"contents[{i}].parts[{j}]", p, parts)
    for k in ("generationConfig", "generation_config"):
        gc = body.get(k)
        if isinstance(gc, dict):
            for sk in ("responseSchema", "response_schema", "responseJsonSchema", "response_json_schema"):
                if sk in gc:
                    gc[sk] = parts.add("response_schema", hash_json(gc[sk]))
            body[k] = parts.add("generation_config", hash_json(gc))
    settings(parts, body, {"contents", "systemInstruction", "system_instruction", "generationConfig",
                           "generation_config"})
    return {"model": model}


def gemini_part(prefix, p, parts):
    if not isinstance(p, dict):
        return parts.add(f"{prefix}.other", hash_json(p))
    p = dict(p)
    for k in ("inline_data", "inlineData"):
        v = p.get(k)
        if isinstance(v, dict):
            v = dict(v)
            mime = v.get("mime_type", v.get("mimeType"))
            # a page image is rendered from a document, as OpenAI's input_image: not itself a file of the split
            kind = "inline_image" if isinstance(mime, str) and mime.startswith("image/") else "inline_data"
            v["data"] = parts.payload(f"{prefix}.{kind}", v.get("data"), kind)
            p[k] = v
            return p
    for k in ("file_data", "fileData"):
        if k in p:
            p[k] = parts.add(f"{prefix}.file_data", hash_json(p[k]), "file_data")
            return p
    if "text" in p:
        p["text"] = parts.text(f"{prefix}.text", p["text"])
        return p
    return parts.add(f"{prefix}.{'_'.join(sorted(p)) or 'empty'}", hash_json(p))


def openai_model(body, parts):
    model = body.get("model")
    body["model"] = parts.text("model", model)
    return model


def openai_chat_parts(match, body, parts):
    if not isinstance(body, dict):
        return {}
    model = openai_model(body, parts)
    msgs = body.get("messages")
    if isinstance(msgs, list):
        for i, m in enumerate(msgs):
            if isinstance(m, dict):
                m["content"] = openai_content(f"messages[{i}]", m.get("content"), parts)
    if "response_format" in body:
        body["response_format"] = parts.add("response_schema", hash_json(body["response_format"]))
    settings(parts, body, {"model", "messages", "response_format"})
    return {"model": model}


def openai_responses_parts(match, body, parts):
    if not isinstance(body, dict):
        return {}
    model = openai_model(body, parts)
    if "instructions" in body:
        body["instructions"] = parts.text("instructions", body["instructions"])
    inp = body.get("input")
    if isinstance(inp, str):
        body["input"] = parts.text("input.text", inp)
    elif isinstance(inp, list):
        for i, item in enumerate(inp):
            if isinstance(item, dict) and "content" in item:
                item["content"] = openai_content(f"input[{i}]", item["content"], parts)
            else:
                inp[i] = parts.add(f"input[{i}].item", hash_json(item))
    text = body.get("text")
    if isinstance(text, dict) and "format" in text:
        text["format"] = parts.add("response_schema", hash_json(text["format"]))
    settings(parts, body, {"model", "instructions", "input"})
    return {"model": model}


def openai_content(prefix, content, parts):
    if isinstance(content, str):
        return parts.text(f"{prefix}.text", content)
    if not isinstance(content, list):
        return parts.add(f"{prefix}.content", hash_json(content))
    out = []
    for j, item in enumerate(content):
        name = f"{prefix}.content[{j}]"
        kind = item.get("type") if isinstance(item, dict) else None
        if not isinstance(kind, str) or not re.fullmatch(r"[a-z_]{1,32}", kind):
            out.append(parts.add(f"{name}.other", hash_json(item)))
            continue
        item = dict(item)
        name = f"{name}.{kind}"
        if kind in ("text", "input_text"):
            item["text"] = parts.text(name, item.get("text"))
        elif kind == "file" and isinstance(item.get("file"), dict) and "file_data" in item["file"]:
            f = dict(item["file"])
            f["file_data"] = parts.payload(name, f["file_data"], kind)
            item["file"] = f
        elif kind == "input_file" and "file_data" in item:
            item["file_data"] = parts.payload(name, item["file_data"], kind)
        elif kind == "image_url" and isinstance(item.get("image_url"), dict):
            u = dict(item["image_url"])
            u["url"] = parts.payload(name, u.get("url"), kind)
            item["image_url"] = u
        elif kind == "input_image" and "image_url" in item:
            item["image_url"] = parts.payload(name, item["image_url"], kind)
        else:
            item = parts.add(name, hash_json(item), kind)
        out.append(item)
    return out


class Route:
    def __init__(self, provider, endpoint, pattern, auth_header, auth_prefix, extract):
        self.provider, self.endpoint = provider, endpoint
        self.pattern = re.compile(pattern)
        self.auth_header, self.auth_prefix, self.extract = auth_header, auth_prefix, extract


ROUTES = [
    Route("gemini", "generateContent", r"^/v1beta/models/(?P<model>[A-Za-z0-9][A-Za-z0-9._-]{0,127}):generateContent$",
          "x-goog-api-key", "", gemini_parts),
    Route("openai", "chat.completions", r"^/v1/chat/completions$", "authorization", "Bearer ", openai_chat_parts),
    Route("openai", "responses", r"^/v1/responses$", "authorization", "Bearer ", openai_responses_parts),
]
AUTH_HEADERS = {r.auth_header for r in ROUTES}
UPSTREAMS = {"gemini": "https://generativelanguage.googleapis.com", "openai": "https://api.openai.com"}


def request_parts(route, match, query, body):
    parts = Parts()
    parts.add("endpoint", sha(f"{route.provider}:{route.endpoint}".encode()))
    if query:
        parts.add("query", sha(query.encode()))
    meta = route.extract(match, body, parts) or {}
    parts.add("envelope", hash_json(body))
    meta = {**meta, "endpoint": route.endpoint}
    key = hash_json({"provider": route.provider, "parts": parts.hashes})
    return key, parts, meta


# -------------------------------------------------------------------------------------- files

class BadFile(Exception):
    pass


def load_json(path):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError) as e:
        raise BadFile(f"{os.path.basename(path)}: {type(e).__name__}") from None


def response_body(obj, where):
    given = [k for k in ("body", "body_text", "body_b64") if k in obj]
    if len(given) > 1:
        raise BadFile(f"{where}: more than one of body, body_text, body_b64")
    if not given:
        return b""
    k = given[0]
    if k == "body":
        return json.dumps(obj["body"], separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    if k == "body_text":
        if not isinstance(obj[k], str):
            raise BadFile(f"{where}: body_text is not a string")
        return obj[k].encode("utf-8")
    raw = decode_b64(obj[k]) if isinstance(obj[k], str) else None
    if raw is None:
        raise BadFile(f"{where}: body_b64 is not base64")
    return raw


def response_headers(obj, where, allowlist):
    h = obj.get("headers", {})
    if not isinstance(h, dict) or not all(isinstance(k, str) and isinstance(v, str) for k, v in h.items()):
        raise BadFile(f"{where}: headers must map strings to strings")
    if any(re.search(r"[\r\n]", k + v) for k, v in h.items()):
        raise BadFile(f"{where}: header with a line break")
    lower = {k.lower(): v for k, v in h.items()}
    lower.pop("content-length", None)
    lower.pop("transfer-encoding", None)
    if allowlist:
        lower = {k: v for k, v in lower.items() if k in ALLOWED_HEADERS}
    return lower


def load_faults(root, provider):
    d = os.path.join(root, "faults", provider)
    try:
        names = sorted(n for n in os.listdir(d) if n.endswith(".json"))
    except FileNotFoundError:
        return []
    faults = []
    for n in names:
        case = n[:-5]
        obj = load_json(os.path.join(d, n))
        where = f"faults/{provider}/{n}"
        if not isinstance(obj, dict):
            raise BadFile(f"{where}: not an object")
        cites = obj.get("cites")
        if not isinstance(cites, str) or not cites.startswith("https://"):
            raise BadFile(f"{where}: missing `cites` (https URL of the provider documentation it copies)")
        match = obj.get("match")
        if not isinstance(match, dict) or not match or not set(match) <= FAULT_MATCH_KEYS:
            raise BadFile(f"{where}: `match` needs one or more of {sorted(FAULT_MATCH_KEYS)}")
        responses = obj.get("responses")
        if not isinstance(responses, list) or not responses:
            raise BadFile(f"{where}: `responses` must be a non-empty list")
        seq = []
        for i, r in enumerate(responses):
            w = f"{where} responses[{i}]"
            if not isinstance(r, dict):
                raise BadFile(f"{w}: not an object")
            drop = r.get("drop_connection", False) is True
            status = r.get("status")
            if not drop and not (isinstance(status, int) and 100 <= status <= 599):
                raise BadFile(f"{w}: status must be an HTTP status")
            delay = r.get("delay_ms", 0)
            if not isinstance(delay, int) or delay < 0:
                raise BadFile(f"{w}: delay_ms must be a non-negative integer")
            seq.append({"status": status, "headers": response_headers(r, w, allowlist=False),
                        "body": response_body(r, w), "delay_ms": delay, "drop": drop})
        faults.append((case, match, seq))
    return faults


def fault_matches(match, key, parts, meta):
    for k, v in match.items():
        if k == "key" and v != key:
            return False
        if k == "document_sha256" and v not in parts.documents:
            return False
        if k in ("model", "endpoint") and v != meta.get(k):
            return False
    return True


def load_recording(root, provider, key):
    path = os.path.join(root, "recordings", provider, key + ".json")
    if not os.path.isfile(path):
        return None
    obj = load_json(path)
    where = f"recordings/{provider}/{key}.json"
    if not isinstance(obj, dict) or not isinstance(obj.get("status"), int):
        raise BadFile(f"{where}: no status")
    return {"status": obj["status"], "headers": response_headers(obj, where, allowlist=True),
            "body": response_body(obj, where), "delay_ms": 0, "drop": False}


def nearest_recording(root, provider, hashes):
    d = os.path.join(root, "recordings", provider)
    try:
        names = sorted(n for n in os.listdir(d) if n.endswith(".json"))
    except FileNotFoundError:
        return None, {}
    best = (None, -1, {})
    for n in names:
        try:
            rp = load_json(os.path.join(d, n)).get("request_parts")
        except (BadFile, AttributeError):
            continue
        if not isinstance(rp, dict):
            continue
        same = sum(1 for k, v in hashes.items() if rp.get(k) == v)
        if same > best[1]:
            best = (n[:-5], same, rp)
    return best[0], best[2]


def write_atomic(path, obj):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path), prefix=".tmp-", suffix=".json")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump(obj, f, indent=2, sort_keys=True, ensure_ascii=False)
            f.write("\n")
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


# -------------------------------------------------------------------------------------- server

class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None                                   # a 3xx comes back as HTTPError and is passed on


class State:
    def __init__(self, args):
        self.root = args.dir
        self.expect_key = args.expect_key
        self.record = args.record
        self.upstream = args.upstream
        self.upstream_base = args.upstream_url or (UPSTREAMS[args.upstream] if args.upstream else None)
        handlers = [NoRedirect(), urllib.request.HTTPSHandler(context=ssl.create_default_context())]
        if args.upstream_url:
            handlers.append(urllib.request.ProxyHandler({}))   # loopback stand-in: never via a proxy
        self.opener = urllib.request.build_opener(*handlers)
        self.lock = threading.Lock()
        self.log = []
        self.counters = {}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "llm_replay"
    sys_version = ""
    state: State = None

    def log_message(self, *a):
        pass                                          # the request log is /__requests; no paths on stderr

    # --- plumbing
    def respond(self, status, headers, body, entry=None):
        self.send_response(status)
        for k, v in headers.items():
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
        if entry is not None:
            entry["status"] = status

    def respond_json(self, status, obj, entry=None):
        self.respond(status, {"Content-Type": "application/json"},
                     json.dumps(obj, indent=1, sort_keys=True).encode(), entry)

    def append(self, entry):
        with self.state.lock:
            entry["seq"] = len(self.state.log) + 1
            self.state.log.append(entry)

    def redact(self, text, key):
        text = re.sub(r"(?i)(key=)[^&#]*", r"\1***", text)
        for k in (key, self.state.expect_key):
            if k:
                text = text.replace(k, "***")
        return text

    def guard(self, entry, reason, message, key=None):
        entry["guard"] = reason
        entry["outcome"] = "guard:" + reason
        entry["path"] = self.redact(entry["path"], key)
        eprint(f"guard {reason}: {message}")
        self.respond_json(400, {"error": "llm_replay.guard", "guard": reason, "message": message}, entry)

    def do_GET(self):
        self.dispatch("GET")

    def do_POST(self):
        self.dispatch("POST")

    def do_PUT(self):
        self.dispatch("PUT")

    def do_DELETE(self):
        self.dispatch("DELETE")

    def do_PATCH(self):
        self.dispatch("PATCH")

    # --- routing
    def dispatch(self, method):
        raw = self.path
        path, _, query = raw.partition("?")
        if path in ("/__requests", "/__reset"):
            return self.control(method, path)
        entry = {"time": now(), "method": method, "path": raw}
        try:
            self.handle_provider(method, raw, path, query, entry)
        finally:
            self.append(entry)

    def control(self, method, path):
        n = int(self.headers.get("Content-Length") or 0)
        if 0 < n <= MAX_REQUEST:
            self.rfile.read(n)
        if path == "/__requests" and method == "GET":
            with self.state.lock:
                log = list(self.state.log)
            return self.respond_json(200, {"count": len(log), "requests": log})
        if path == "/__reset" and method == "POST":
            with self.state.lock:
                self.state.log.clear()
                self.state.counters.clear()
            return self.respond_json(200, {"reset": True})
        self.close_connection = True
        return self.respond_json(405, {"error": "llm_replay.method"})

    def handle_provider(self, method, raw, path, query, entry):
        unquoted = urllib.parse.unquote_plus(raw)
        if re.search(r"(?i)(^|[?&;])key=", query) or re.search(r"(?i)[?&;]key=", unquoted):
            return self.guard(entry, "key_in_url", "a key= parameter in the URL; the key belongs in a header")
        route, match = None, None
        for r in ROUTES:
            match = r.pattern.match(path)
            if match:
                route = r
                break
        if route is None:
            self.close_connection = True
            entry["outcome"] = "no_route"
            return self.respond_json(404, {"error": "llm_replay.route", "message": "no such route"}, entry)
        entry["provider"] = route.provider
        if method != "POST":
            self.close_connection = True
            entry["outcome"] = "method"
            return self.respond_json(405, {"error": "llm_replay.method"}, entry)

        # --- the key: only in the provider's own header
        value = self.headers.get(route.auth_header)
        key = None
        if value is not None and value.startswith(route.auth_prefix):
            key = value[len(route.auth_prefix):]
        known = [k for k in (key, self.state.expect_key) if k]
        for k in known:
            if k in raw or k in unquoted:
                return self.guard(entry, "key_in_url", "the API key appears in the URL", k)
        others = [h for h in AUTH_HEADERS if h != route.auth_header and self.headers.get(h) is not None]
        if not key or others or len(self.headers.get_all(route.auth_header) or []) != 1:
            return self.guard(entry, "auth_header",
                              f"{route.provider} expects the key in exactly one `{route.auth_header}` "
                              f"header{' with ' + route.auth_prefix.strip() if route.auth_prefix else ''} "
                              f"and no other auth header", key)
        if not self.state.record and key != self.state.expect_key:
            return self.guard(entry, "auth_mismatch", "the key is not the replay dummy key", key)

        # --- the body
        if self.headers.get("Transfer-Encoding"):
            self.close_connection = True
            entry["outcome"] = "length"
            return self.respond_json(411, {"error": "llm_replay.length"}, entry)
        try:
            n = int(self.headers.get("Content-Length", ""))
        except ValueError:
            n = -1
        if not 0 <= n <= MAX_REQUEST:
            self.close_connection = True
            entry["outcome"] = "length"
            return self.respond_json(411 if n < 0 else 413, {"error": "llm_replay.length"}, entry)
        data = self.rfile.read(n)
        if any(k.encode() in data for k in known):
            return self.guard(entry, "key_in_body", "the API key appears in the request body", key)
        try:
            body = json.loads(data)
        except ValueError:
            return self.guard(entry, "bad_json", "the request body is not JSON", key)

        rkey, parts, meta = request_parts(route, match, query, body)
        entry.update({"key": rkey, "parts": parts.hashes, "model": meta.get("model")})
        if self.state.record:
            return self.record(route, raw, data, key, rkey, parts, meta, entry)
        return self.replay(route, rkey, parts, meta, entry)

    # --- replay
    def replay(self, route, rkey, parts, meta, entry):
        st = self.state
        try:
            chosen = [(c, s) for c, m, s in load_faults(st.root, route.provider)
                      if fault_matches(m, rkey, parts, meta)]
            if len(chosen) > 1:
                raise BadFile("several fault files match this request: " + ", ".join(c for c, _ in chosen))
            if chosen:
                case, seq = chosen[0]
                with st.lock:
                    n = st.counters.get((route.provider, case, rkey), 0)
                    st.counters[(route.provider, case, rkey)] = n + 1
                i = min(n, len(seq) - 1)
                entry["outcome"] = f"fault:{case}#{i + 1}"
                return self.send_canned(seq[i], entry)
            rec = load_recording(st.root, route.provider, rkey)
        except BadFile as e:
            entry["outcome"] = "bad_file"
            eprint("bad file:", e)
            return self.respond_json(MISS_STATUS, {"error": "llm_replay.bad_fault", "message": str(e)}, entry)
        if rec is not None:
            entry["outcome"] = "recording"
            return self.send_canned(rec, entry)

        nearest, rp = nearest_recording(st.root, route.provider, parts.hashes)
        differs = sorted(k for k in parts.hashes if k in rp and rp[k] != parts.hashes[k])
        diag = {
            "error": "llm_replay.miss", "provider": route.provider, "key": rkey,
            "request_parts": parts.hashes, "request_meta": meta, "nearest": nearest,
            "differs": differs,
            "only_in_request": sorted(k for k in parts.hashes if nearest and k not in rp),
            "only_in_recording": sorted(k for k in rp if k not in parts.hashes),
        }
        entry["outcome"] = "miss"
        entry["differs"] = differs
        eprint(f"MISS {route.provider} {rkey} nearest={nearest} differs={differs}")
        return self.respond_json(MISS_STATUS, diag, entry)

    def send_canned(self, r, entry):
        if r["delay_ms"]:
            time.sleep(r["delay_ms"] / 1000.0)
        if r["drop"]:
            entry["status"] = None
            self.close_connection = True
            # Linger 0: closing sends RST, the client sees a connection reset with no response.
            self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            return
        self.respond(r["status"], r["headers"], r["body"], entry)

    # --- record
    def record(self, route, raw, data, key, rkey, parts, meta, entry):
        st = self.state
        if route.provider != st.upstream:
            return self.guard(entry, "wrong_provider",
                              f"recording {st.upstream}, not {route.provider}", key)
        url = st.upstream_base.rstrip("/") + raw
        req = urllib.request.Request(url, data=data, method="POST", headers={
            "Content-Type": self.headers.get("Content-Type", "application/json"),
            route.auth_header: route.auth_prefix + key,
            "Accept-Encoding": "identity",
            "User-Agent": "erpl-edi-llm-replay",
        })
        try:
            try:
                resp = st.opener.open(req, timeout=600)
            except urllib.error.HTTPError as e:
                resp = e                              # 3xx/4xx/5xx: recorded as they came
            status = resp.status if hasattr(resp, "status") else resp.code
            headers = {k.lower(): v for k, v in resp.headers.items()}
            body = resp.read(MAX_UPSTREAM_RESPONSE + 1)
            resp.close()
        except (urllib.error.URLError, OSError, http.client.HTTPException) as e:
            entry["outcome"] = "upstream_error"
            eprint("upstream error:", self.redact(f"{type(e).__name__}: {e}", key))
            return self.respond_json(502, {"error": "llm_replay.upstream", "message": type(e).__name__}, entry)
        if len(body) > MAX_UPSTREAM_RESPONSE:
            entry["outcome"] = "upstream_error"
            return self.respond_json(502, {"error": "llm_replay.upstream", "message": "response too large"}, entry)
        if headers.get("content-encoding", "identity") != "identity":
            entry["outcome"] = "upstream_error"
            return self.respond_json(502, {"error": "llm_replay.upstream", "message": "compressed response"}, entry)

        kb = key.encode()
        body = body.replace(kb, b"***")
        kept = {k: v.replace(key, "***") for k, v in headers.items() if k in ALLOWED_HEADERS}
        if status != 200:
            # Only real answers are kept: a 429 of a spending cap, a 5xx or a redirect must never be committed as
            # a recording (faults/ holds such cases, hand-written). The response still goes back to the caller, and
            # an older file under the same key is removed, so a stale recording cannot answer for it either.
            stale = os.path.join(st.root, "recordings", route.provider, rkey + ".json")
            if os.path.exists(stale):
                os.unlink(stale)
            entry["outcome"] = "not_recorded"
            eprint(f"REFUSED recording {route.provider}/{rkey}.json: status {status}, not 200; nothing kept")
            return self.respond(status, kept, body, entry)
        rec = {"provider": route.provider, "key": rkey, "request_parts": parts.hashes,
               "request_meta": meta, "status": status, "headers": kept}
        try:
            rec["body_text"] = body.decode("utf-8")
        except UnicodeDecodeError:
            rec["body_b64"] = base64.b64encode(body).decode("ascii")
        write_atomic(os.path.join(st.root, "recordings", route.provider, rkey + ".json"), rec)
        entry["outcome"] = "recorded"
        eprint(f"recorded {route.provider}/{rkey}.json status {status}")
        self.respond(status, kept, body, entry)


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = False

    def handle_error(self, request, client_address):
        if isinstance(sys.exc_info()[1], (ssl.SSLError, ConnectionError)):
            eprint(f"TLS/connection error: {type(sys.exc_info()[1]).__name__}")  # a refused certificate, a reset
            return
        super().handle_error(request, client_address)


def check_upstream_url(u):
    p = urllib.parse.urlsplit(u)
    try:
        port = p.port
    except ValueError:
        return False
    return (p.scheme == "http" and p.netloc == f"127.0.0.1:{port}" and port is not None and 0 < port
            and p.path in ("", "/") and not p.query and not p.fragment)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Loopback LLM provider: replays recordings and faults for CI.")
    ap.add_argument("--dir", default="test/data/llm", help="root with recordings/ and faults/")
    ap.add_argument("--port", type=int, default=0, help="port on 127.0.0.1 (default: a free one)")
    ap.add_argument("--expect-key", default="erpl-edi-replay-dummy-key",
                    help="the dummy key replay requests must carry in the auth header")
    ap.add_argument("--record", action="store_true",
                    help="forward to the real provider and store its responses (needs LLM_RECORD_ALLOW=1)")
    ap.add_argument("--upstream", choices=sorted(UPSTREAMS), help="the provider to record from")
    ap.add_argument("--upstream-url", help=argparse.SUPPRESS)   # tests only: http://127.0.0.1:<port>
    ap.add_argument("--tls-cert", help="replay over HTTPS with this PEM certificate chain (the offline TLS test)")
    ap.add_argument("--tls-key", help="the PEM private key of --tls-cert")
    args = ap.parse_args(argv)

    if args.upstream_url and not args.record:
        ap.error("--upstream-url needs --record")
    if args.upstream_url and not check_upstream_url(args.upstream_url):
        ap.error("--upstream-url accepts only http://127.0.0.1:<port>")
    if args.record:
        if os.environ.get("LLM_RECORD_ALLOW") != "1":
            ap.error("record mode calls a real provider with a real key: set LLM_RECORD_ALLOW=1")
        if not args.upstream:
            ap.error("--record needs --upstream gemini|openai")
    elif args.upstream:
        ap.error("--upstream needs --record")
    if not os.path.isdir(args.dir):
        ap.error(f"--dir {args.dir}: not a directory")
    if bool(args.tls_cert) != bool(args.tls_key):
        ap.error("--tls-cert and --tls-key go together")
    if args.tls_cert and args.record:
        ap.error("--tls-cert is for replay only")

    Handler.state = State(args)
    httpd = Server(("127.0.0.1", args.port), Handler)
    if args.tls_cert:
        # The handshake runs in the handler thread (first read), so a client that refuses the certificate costs one
        # thread, never the accept loop, and reaches no route: it is not in the request log.
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(args.tls_cert, args.tls_key)
        httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True, do_handshake_on_connect=False)
    print(f"LLM_REPLAY_PORT={httpd.server_address[1]}", flush=True)
    if args.record:
        eprint(f"RECORDING from {args.upstream} into {os.path.join(args.dir, 'recordings', args.upstream)}")
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())

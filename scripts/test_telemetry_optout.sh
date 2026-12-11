#!/usr/bin/env bash
# Telemetry sentinel: point erpl_edi's telemetry at a loopback recorder (ERPL_EDI_TELEMETRY_HOST)
# and check what leaves the process.
#   - no opt-out: the load event arrives, and it carries no SQL, path or file content;
#   - DO_NOT_TRACK=1 or DATAZOO_DISABLE_TELEMETRY=1: nothing arrives at all.
set -euo pipefail
cd "$(dirname "$0")/.."
DUCKDB=build/release/duckdb
EXT=build/release/extension/erpl_edi/erpl_edi.duckdb_extension
work=$(mktemp -d)
trap 'kill "$srv" 2>/dev/null || true; rm -rf "$work"' EXIT

cat > "$work/recorder.py" <<'EOF'
import http.server, sys
out = sys.argv[1]
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        with open(out, "ab") as f:
            f.write(self.path.encode() + b" " + body + b"\n")
        self.send_response(200); self.end_headers(); self.wfile.write(b"{}")
    def log_message(self, *a): pass
s = http.server.HTTPServer(("127.0.0.1", 0), H)
open(out + ".port", "w").write(str(s.server_port))
s.serve_forever()
EOF
python3 -I "$work/recorder.py" "$work/requests.log" &
srv=$!
for _ in $(seq 50); do [ -s "$work/requests.log.port" ] && break; sleep 0.1; done
[ -s "$work/requests.log.port" ] || { echo "FAIL telemetry sentinel: recorder did not start"; exit 1; }
host="http://127.0.0.1:$(cat "$work/requests.log.port")"

sql="LOAD '$EXT'; SELECT count(*) FROM read_invoice('test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml');"
run() { # env assignments..., then the run's label
	: > "$work/requests.log"
	env -u CI -u GITHUB_ACTIONS -u DO_NOT_TRACK -u DATAZOO_DISABLE_TELEMETRY ERPL_EDI_TELEMETRY_HOST="$host" "$@" \
		"$DUCKDB" -unsigned -no-agent -c "$sql" >/dev/null
	sleep 1 # the batch is flushed at exit; give the recorder a moment
	wc -l < "$work/requests.log"
}

n=$(run)
[ "$n" -ge 1 ] || { echo "FAIL telemetry sentinel: no event without an opt-out (is the host override wired?)"; exit 1; }
if grep -qE "01\.01a-INVOICE|read_invoice|123456XX|SELECT" "$work/requests.log"; then
	echo "FAIL telemetry sentinel: an event carries SQL, a path or document content"; exit 1
fi
for optout in DO_NOT_TRACK=1 DATAZOO_DISABLE_TELEMETRY=1; do
	n=$(run "$optout")
	[ "$n" -eq 0 ] || { echo "FAIL telemetry sentinel: $optout still sent $n request(s)"; exit 1; }
done
echo "ok   telemetry sentinel: load event sent without opt-out, nothing with DO_NOT_TRACK / DATAZOO_DISABLE_TELEMETRY"

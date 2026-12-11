# erpl_edi telemetry

`erpl_edi` sends pseudonymous usage telemetry when it loads, so we can see which versions and
platforms are in use. It is **on by default**. It never carries what you query or read.

## Turn it off

Set one of these in the environment **before DuckDB starts**:

```text
export DO_NOT_TRACK=1                  # the cross-tool convention
export DATAZOO_DISABLE_TELEMETRY=1     # all DataZoo extensions
```

Either one is checked before anything is queued, so nothing leaves the machine.
`scripts/test_telemetry_optout.sh` proves this against a loopback recorder on every gate run.

`SET erpl_telemetry_enabled = false;` turns off events from that point on. erpl_edi sends nothing
after loading, so for erpl_edi alone this setting has no effect: the load event has been sent by
the time a `SET` can run. Use the environment variables.

`ERPL_EDI_TELEMETRY_HOST` sends the events to another collector (for example a self-hosted one).

## What is sent

At load, three requests to PostHog in the EU (`eu.i.posthog.com`):
- `$groupidentify` for the `deployment` group (the machine id below);
- `extension_loaded` and the legacy `extension_load` (sent once more for one release), each with
  `extension_name` (`erpl_edi`), `extension_version` and `extension_platform`.

Each carries the shared DataZoo envelope (`telemetry_schema: 2`): product and version, DuckDB
version, OS, architecture, platform, whether it runs in CI or a container, and a per-process session
id. The full schema is in [`posthog-telemetry/TELEMETRY-SCHEMA.md`](posthog-telemetry/TELEMETRY-SCHEMA.md).

`distinct_id` is pseudonymous: the salted SHA-256 of the OS machine id. Without one it falls back to
a MAC address, which has far less entropy: a hash of a MAC can be brute-forced. In containers
without either, a per-process id is used and no profile is created.

## What is never sent

SQL text, file names or paths, document contents, invoice data, error messages, or hashes of any of
them. erpl_edi emits no events while it reads documents.

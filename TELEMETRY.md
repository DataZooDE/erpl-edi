# erpl_edi telemetry

`erpl_edi` sends anonymous usage telemetry so we can see which versions and platforms are in use.
It is **on by default** and **easy to turn off**.

## Turn it off

```text
SET erpl_telemetry_enabled = false;   -- this session
```

```text
export DATAZOO_DISABLE_TELEMETRY=1     # environment: nothing leaves the machine
```

The environment switch is enforced at the transport, so nothing is sent from any code path.

## What is sent

One event when the extension loads (`extension_loaded`) carries:
- `extension_name` (`erpl_edi`), `extension_version` and `extension_platform`;
- the shared DataZoo envelope (`telemetry_schema: 2`): product and version, DuckDB version, OS,
  architecture, platform, whether it runs in CI or a container, and a per-process session id;
- `distinct_id`: a pseudonymous per-machine id, the salted SHA-256 of the OS machine id (or a MAC
  address). In containers without either, a per-process id is used and no profile is created.

The full schema is in [`posthog-telemetry/TELEMETRY-SCHEMA.md`](posthog-telemetry/TELEMETRY-SCHEMA.md).

## What is never sent

SQL text, file names or paths, document contents, invoice data, error messages, or hashes of any of
them. erpl_edi emits no events while it reads documents.

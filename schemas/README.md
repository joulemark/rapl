# Result schema

Version 0.1.0 (draft) of `result.schema.json`: one document per successful measurement, stored in `results` as one line of JSONL.

## Rules

- Every run is stored. Raw values are never changed afterward; summaries and idle subtraction are computed in `results`.
- Every field is required. If `rapl` cannot capture a value, the measurement is invalid. A field is only added to the schema after it is shown to be available on the measurement machine.
- `rapl` writes `runs`, `machine`, and `key.raplVersion`. The pipeline adds the other fields, because `rapl` holds no language logic.
- Energy covers the whole CPU package. CPU time and memory cover the measured cgroup only.
- Documents are untrusted input. Validate them against the schema, which rejects unknown fields, before use.

Failed attempts are not covered by this schema and need their own record.

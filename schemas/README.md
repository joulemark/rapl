# Result schema

Version 0.2.0 (draft) of `result.schema.json`: one document per successful measurement, stored in `results` as one line of JSONL.

## Rules

- Every run is stored. Raw values are never changed afterward; summaries and idle subtraction are computed in `results`.
- Every field is required. If `rapl` cannot capture a value, the measurement is invalid. A field is only added to the schema after it is shown to be available on the measurement machine.
- `rapl` writes `schema`, `key.raplVersion`, `machine`, and `runs` with one run. The pipeline adds the other fields, because `rapl` holds no language logic. The output of `rapl` alone does not validate.
- Documents are untrusted input. Validate them against the schema, which rejects unknown fields, before use.

Failed attempts are not covered by this schema and need their own record.

## Values of a run

| Field | Meaning |
|---|---|
| `cores`, `cpus` | `single`: exactly the one CPU given to `rapl`. `multi`: all CPUs the command was allowed to use when it started. |
| `energyUj` | Energy per RAPL domain of the whole CPU package, from the start of the command until it exits |
| `durationNs` | Same interval, including loading the program |
| `cpuTimeUs` | CPU time of the measured cgroup |
| `memoryPeakBytes` | `memory.peak` of the measured cgroup, including kernel memory and page cache charged to it |
| `memoryAverageBytes` | Time-weighted mean of `memory.current`, sampled when the program is loaded and then every 10 ms by default |
| `cacheMisses` | Generic hardware cache miss event, measured cgroup, all CPUs |
| `temperatureMilliC` | Mean CPU temperature (`k10temp` Tctl or `coretemp` package), sampled about every 100 ms |
| `frequencyKHz` | Mean clock frequency, sampled like the temperature: of the pinned CPU for `single`, of all online CPUs for `multi` |

`key.toolchainDigest` is the checksum of the installed toolchain as `sha256:` or `sha512:` value, or the image digest for a toolchain that runs in a container.

## Changes

- 0.2.0: `key.imageDigest` became `key.toolchainDigest`; `runs[].cores` and `runs[].cpus` were added. No data of 0.1.0 exists.

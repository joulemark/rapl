<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/joulemark/.github/main/assets/logo/lockup-horizontal-on-dark.svg">
  <img src="https://raw.githubusercontent.com/joulemark/.github/main/assets/logo/lockup-horizontal-on-light.svg" alt="Joulemark" width="280">
</picture>

Measurement tool for the energy, CPU usage, and RAM usage of a command.

## Contains

- `rapl`, a static command-line tool written in C ([sources](src))
- [Result schema](schemas/result.schema.json) (draft) and [its rules](schemas/README.md)
- Unit, schema, and integration [tests](tests)

## Does not contain

- Language-specific logic: `language-<name>` repositories
- Results: [`results`](https://github.com/joulemark/results)

## Usage

Building needs Linux on x86-64, `just` 1.60.0, and `gcc-14` with the static C library. Measuring needs cgroup v2 with `memory.peak` (Linux 5.19 or later), RAPL through powercap, and a CPU temperature sensor.

- `just install` downloads the pinned tools into `.toolchains/`.
- `just build` builds `build/release/rapl`.
- `just ci` runs static analysis and the sanitizer tests. Tests that need a cgroup are skipped if none is delegated to the user.
- `sudo "$(command -v just)" test-root` runs the integration tests as root, after `just ci`. It creates temporary cgroups and may enable the `cpuset` controller.
- `sudo build/release/rapl --output result.json --order 1 --cores single --cpu 2 -- <command>` measures one run on one logical CPU.
- `sudo build/release/rapl --output result.json --order 1 --cores multi -- <command>` measures one run without a CPU restriction.
- `build/release/rapl --help` lists all options and exit codes.

`rapl` opens the counters as root and then runs the command as the user who called `sudo`, without supplementary groups and without a way to gain privileges. The command is started directly, never through a shell.

## Status

The first version is tested against a simulated sysfs; measurements on the target machine are not verified yet, and its overhead is unknown. The `steady` profiles are not supported.

## License

MIT, see [LICENSE](https://github.com/joulemark/rapl/blob/main/LICENSE).

The Joulemark name and logo are all rights reserved, see [NOTICE](https://github.com/joulemark/.github/blob/main/NOTICE.md).

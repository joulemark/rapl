# Machine setup for `rapl`

What the measurement machine needs and what `rapl` changes on it. The commands have not been run yet.

## Install

Build as an unprivileged user, then install a root-owned copy:

```bash
just ci
sudo install -o root -g root -m 0755 build/release/rapl /usr/local/bin/rapl
```

Never run `build/release/rapl` with `sudo`: the user can replace it.

A `sudoers` rule names the installed binary only. Add it after `sudo bash tests/integration.sh root` passes.

```text
jm-runner ALL=(root) NOPASSWD: /usr/local/bin/rapl
```

Do not install `rapl` set-user-ID, set-group-ID, or with file capabilities. It refuses to run that way.

## Benchmark account

There is one account. `rapl` runs the measured command as the user who called `sudo` and is its direct parent.

Work that the command starts through a service of the system is not a child of `rapl`. It is not measured, not limited, not killed at the end of the run, and it can change files of the account, including results. The account therefore has:

- no lingering (`sudo loginctl disable-linger jm-runner`),
- no user services: mask its user manager,
- no `cron` or `at` jobs (list it in `/etc/cron.deny` and `/etc/at.deny`),
- no `ssh` access (`DenyUsers jm-runner` in the `sshd` configuration),
- no membership in privileged groups such as `sudo` or `docker`.

Mask the user manager, so that no `systemd --user` runs for the account:

```bash
sudo systemctl mask "user@$(id -u jm-runner).service"
```

Run the pipeline (the runner) as a system service with `User=jm-runner`, not as a user service.

### Limits of the account do not cover the command

`rapl` puts the measured command into a new cgroup below the root cgroup. Cgroup settings of the account or of the pipeline service, such as `CPUQuota=`, `MemoryMax=`, or `IPAddressDeny=`, do not apply to the command. Only the limits of the run apply, see below. Restrictions that match the user ID, such as the `nftables` rules with `meta skuid`, still apply.

## Limits of a run

Every run gets the same fixed limits. A run that reaches one is invalid.

| Limit | Value | Reason |
|---|---|---|
| `memory.max` | 8 GiB | Leaves about 5 GiB of 14 GiB for the system |
| `memory.swap.max` | 0 | Swapping would distort time, energy, and memory values |
| `pids.max` | 4096 | Stops a fork bomb; runtimes stay far below it |

The values are constants in [`cgroup.h`](../src/cgroup/cgroup.h). Changing them changes the measurement conditions.

A hard deadline protects against a stopped `rapl`: 30 seconds after `--timeout`, a root helper process kills the run and `rapl`. The helper leaves the cgroup of `rapl` for the root cgroup.

## Changes to the system

- `/run/rapl.lock` (root, mode 0600) allows one active run. A second run fails at once.
- `--cores single` writes `+cpuset` to `/sys/fs/cgroup/cgroup.subtree_control` if the controller is not enabled there. `rapl` does not revert it. It stays until reboot or until `systemd` rewrites the file.
- Each run creates the cgroup `/sys/fs/cgroup/rapl-<pid>` and removes it.

## Accepted risk: energy side channel

Energy counters cover the whole CPU package. A user who may run `rapl` can measure very short commands and so read the energy use of the machine at a fine time resolution, including that of other users' processes. This can leak information about those processes. `rapl` does not enforce a minimum duration. Allow only the benchmark account to run it.

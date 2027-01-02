#!/usr/bin/env bash
# Runs the test binary against a fake sysfs and real cgroups. "root" also tests dropping privileges.
#
# In root mode, root never follows a path that the calling user can change: everything lives in a
# new root-owned directory below /var/tmp. The binaries and this script are copied there (read as
# the user). The user owns only user/ and the two counter files that the measured command writes.
# What remains to trust: this script as first read, and the built binaries as they are at the time
# of the copy. Both are writable by the user, so run it only after reviewing them.
#
# Commands for `sh -c` are single-quoted on purpose.
# shellcheck disable=SC2016
set -uo pipefail
umask 022

mode=${1:-user}
tmp= # never taken from the environment; cleanup removes it
failures=0

# Run a command with the rights of the user who owns the files it touches.
as_user() {
    if [[ $mode == root ]]; then
        setpriv --reuid="$SUDO_UID" --regid="$SUDO_GID" --clear-groups -- "$@"
    else
        "$@"
    fi
}

if [[ $mode == root ]]; then
    [[ $EUID == 0 && ${SUDO_UID:-0} != 0 && ${SUDO_GID:-0} != 0 ]] ||
        { echo "integration: run with sudo from an unprivileged user" >&2; exit 1; }
    PATH=/usr/sbin:/usr/bin:/sbin:/bin
    if [[ ${2:-} != staged ]]; then
        repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd) || exit 1
        work=$(mktemp -d /var/tmp/rapl-test.XXXXXX) || exit 1
        trap 'rm -rf -- "$work"' EXIT
        trap 'exit 130' INT TERM HUP
        install -d -m 0755 "$work/bin" || exit 1
        for file in tests/integration.sh build/test/rapl-test build/release/rapl; do
            as_user cat -- "$repo/$file" >"$work/bin/${file##*/}" ||
                { echo "integration: cannot copy $file" >&2; exit 1; }
        done
        chmod 0755 "$work"/bin/*
        chmod 0711 "$work"
        trap - EXIT
        cd "$work" || exit 1
        exec bash "$work/bin/integration.sh" root staged "$repo" "$work"
    fi
    repo=$3
    tmp=$4
    [[ $tmp == /var/tmp/rapl-test.* && $(stat -c %u "$tmp") == 0 ]] || exit 1
    rapl=$tmp/bin/rapl-test
    release=$tmp/bin/rapl
    parent=/sys/fs/cgroup
    user=$SUDO_UID
else
    [[ $EUID != 0 ]] || { echo "integration: run as an unprivileged user, or use 'just test-root'" >&2; exit 1; }
    repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd) || exit 1
    rapl=$repo/build/test/rapl-test
    release=$repo/build/release/rapl
    own=$(sed -n 's/^0:://p' /proc/self/cgroup)
    parent=/sys/fs/cgroup${own%/*}
    user=$EUID
    if [[ ! -w $parent || ! -w $parent/cgroup.procs ]] || ! grep -qw memory "$parent/cgroup.subtree_control" ||
        ! grep -qw pids "$parent/cgroup.subtree_control"; then
        echo "integration: SKIPPED, no cgroup is delegated to this user (covered by 'just test-root')" >&2
        exit 0
    fi
fi

# Only test cgroups; the names do not match the rapl-* of the runs.
janitor_home=$parent/jm-test-janitor-$$
launcher=$parent/jm-test-launcher-$$

# The trap is set before anything can fail or create something that must be removed.
cleanup() {
    local group
    if [[ -n $tmp ]]; then
        rm -f -- "$tmp/setuid/rapl" "$tmp/setgid-rapl"
        rm -rf -- "$tmp"
    fi
    for group in "$launcher" "$janitor_home"; do
        [[ -d $group ]] || continue
        echo 1 >"$group/cgroup.kill"
        for _ in {1..200}; do
            rmdir "$group" 2>/dev/null && break
            sleep 0.01
        done
    done
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
jq=$repo/.toolchains/jq/jq
schema=$repo/schemas/result.schema.json
validator=$repo/tests/validate.jq
[[ -x $rapl && -x $release && -x $jq ]] || { echo "integration: run 'just install test' first" >&2; exit 1; }
[[ $mode == root ]] || tmp=$(mktemp -d "$repo/build/test/tmp.XXXXXX") || exit 1
cd "$tmp" || exit 1

fake=$tmp/root
user_dir=$tmp/user # owned by the user; root touches it only through as_user
log=$tmp/log       # only root (in user mode: the user) can write here
out=$user_dir/result.json
mkdir -m 0700 "$user_dir" "$log"
[[ $mode != root ]] || chown "$SUDO_UID:$SUDO_GID" "$user_dir"
# In root mode the janitor moves to the root cgroup, as in production.
[[ $mode == root ]] || mkdir "$janitor_home" || exit 1

put() { mkdir -p "$(dirname "$fake$1")" && printf '%s\n' "$2" >"$fake$1"; }

# Counters have a fixed width, so a running rapl never reads a half written value.
counter() { printf '%020d\n' "$2" 1<>"$fake/sys/class/powercap/$1/energy_uj"; }

reset() {
    rm -rf -- "$fake"
    as_user rm -f -- "$out"
    local zone
    for zone in intel-rapl:0=package-0 intel-rapl:0:0=core intel-rapl-mmio:0=package-0; do
        put "/sys/class/powercap/${zone%=*}/name" "${zone#*=}"
        put "/sys/class/powercap/${zone%=*}/max_energy_range_uj" 1000000
        put "/sys/class/powercap/${zone%=*}/energy_uj" "$(printf '%020d' 1000)"
    done
    put /sys/class/hwmon/hwmon0/name nvme
    put /sys/class/hwmon/hwmon1/name k10temp
    put /sys/class/hwmon/hwmon1/temp1_label Tctl
    put /sys/class/hwmon/hwmon1/temp1_input 45000
    put /sys/devices/system/cpu/online 0-1
    local cpu
    for cpu in 0 1; do
        put "/sys/devices/system/cpu/cpu$cpu/topology/thread_siblings_list" 0-1
        put "/sys/devices/system/cpu/cpu$cpu/cpufreq/scaling_cur_freq" $((2000000 + cpu * 1000000))
    done
    put /proc/cpuinfo $'processor\t: 0\nmodel name\t: Fake CPU\nmicrocode\t: 0x1'
    # The directories stay root-owned, so these files cannot be replaced by links.
    [[ $mode != root ]] || chown -h "$user" "$fake"/sys/class/powercap/intel-rapl:0{,:0}/energy_uj
}

# rapl with the fake tree; the caller passes all options. LAUNCH is the command prefix for it.
launch() {
    LAUNCH=(env ASAN_OPTIONS=detect_leaks=0 RAPL_TEST_ROOT="$fake" RAPL_TEST_CGROUP="$parent"
        RAPL_TEST_CACHE_MISSES=42 RAPL_TEST_LOCK="$tmp/lock")
    [[ $mode == root ]] || LAUNCH+=(RAPL_TEST_AFFINITY_ONLY=1 RAPL_TEST_JANITOR_CGROUP="$janitor_home")
    LAUNCH+=("$rapl")
}
raw() {
    launch
    "${LAUNCH[@]}" "$@"
}

measure() { raw --output "$out" --order 1 --cores multi "$@"; }

ok() { # description command...
    local what=$1
    shift
    if ! "$@"; then
        echo "FAIL: $what" >&2
        failures=$((failures + 1))
    fi
}

status() { # expected description command...
    local expected=$1 what=$2 actual=0
    shift 2
    "$@" >"$log/stdout" 2>"$log/stderr" || actual=$?
    if [[ $actual != "$expected" ]]; then
        echo "FAIL: $what: exit $actual, expected $expected" >&2
        sed 's/^/    /' "$log/stderr" >&2
        failures=$((failures + 1))
    fi
}

value() { as_user "$jq" -e "$1" "$out" >/dev/null; }
no_result() { as_user test ! -e "$out"; }
no_cgroup() { ! compgen -G "$parent/rapl-*" >/dev/null; }
# The janitor holds the lock until it is done.
idle() {
    for _ in {1..300}; do
        flock -n "$tmp/lock" true && return 0
        sleep 0.01
    done
    return 1
}
# True also if the mount options cannot be read.
nosuid() {
    local options
    options=$(findmnt -no OPTIONS -T "$1") || return 0
    [[ ,$options, == *,nosuid,* ]]
}
gone() { # pid file
    local pid
    pid=$(as_user cat "$1")
    for _ in {1..200}; do
        [[ -e /proc/$pid && $(cut -d' ' -f3 "/proc/$pid/stat" 2>/dev/null) != Z ]] || return 0
        sleep 0.01
    done
    return 1
}
wait_for() { # file
    for _ in {1..500}; do
        [[ -s $1 ]] && return 0
        sleep 0.01
    done
}

# The pipeline's fields, with made-up values, to validate the whole document.
valid_document() {
    local zero digest
    printf -v zero '%040d' 0
    printf -v digest '%064d' 0
    as_user "$jq" --arg c "$zero" --arg d "sha256:$digest" '
        .key += {task: "t", taskVersion: "1.0.0", language: "c", variant: "v", toolchainVersion: "14",
                 toolchainDigest: $d, size: "S", profile: "cold-multi", machineId: "m"}
        | . + {sources: {languageCommit: $c, pipelines: "0.1.0", samples: "0.1.0"},
               idle: {energyUj: 0, durationNs: 1},
               reference: {before: {energyUj: 0, durationNs: 1}, after: {energyUj: 0, durationNs: 1}}}' \
        "$out" | as_user "$jq" -e --slurpfile schema "$schema" -f "$validator" >/dev/null
}

### Result
reset
advance='sleep 0.05
printf "%020d\n" 5000 1<>"$1/intel-rapl:0/energy_uj"
printf "%020d\n" 3000 1<>"$1/intel-rapl:0:0/energy_uj"'
status 0 "measure" measure -- sh -c "$advance" sh "$fake/sys/class/powercap"
ok "energy per domain" value '.runs[0].energyUj == {"package-0": 4000, "core": 2000}'
ok "context" value '.runs[0] | .temperatureMilliC == 45000 and .frequencyKHz == 2500000 and .cacheMisses == 42'
ok "time" value '.runs[0] | .durationNs >= 50000000 and .order == 1'
ok "multi records its CPUs" value '.runs[0] | .cores == "multi" and (.cpus | length) >= 1'
ok "document matches the schema" valid_document
ok "partial document has only the fields of rapl" value 'keys == ["key", "machine", "runs", "schema"]'
ok "cgroup removed" no_cgroup

### Counter overflow
reset
counter intel-rapl:0 999000
status 0 "one wraparound" measure -- sh -c 'printf "%020d\n" 500 1<>"$1/intel-rapl:0/energy_uj"' sh "$fake/sys/class/powercap"
ok "one wraparound value" value '.runs[0].energyUj["package-0"] == 1500'
reset
counter intel-rapl:0 500000
wraps='for v in 900000 100000 900000 100000; do sleep 0.4; printf "%020d\n" $v 1<>"$1/intel-rapl:0/energy_uj"; done'
status 0 "several wraparounds" measure -- sh -c "$wraps" sh "$fake/sys/class/powercap"
ok "several wraparounds value" value '.runs[0].energyUj["package-0"] == 1600000'

### Exit status and launcher; no result without success
reset
status 7 "exit status" measure -- sh -c 'exit 7'
status 143 "signal death" measure -- sh -c 'kill -TERM $$'
status 127 "not found" measure -- no-such-command-here
as_user sh -c 'echo "echo shell" >"$1"; chmod 755 "$1"' sh "$user_dir/script"
status 126 "no shell fallback" measure -- "$user_dir/script"
status 126 "not executable" measure -- /etc/passwd
ok "no result for failures" no_result
ok "cgroups removed after failures" no_cgroup
status 0 "arguments are passed unchanged" measure -- printf '%s|' '$(id)' '; id' 'a b' '*' --cores
ok "argument text" test "$(<"$log/stdout")" = '$(id)|; id|a b|*|--cores|'

### Processes
reset
status 124 "timeout" measure --timeout 1 -- sh -c 'sleep 30 & echo $! >"$1"; wait' sh "$user_dir/pid"
ok "timeout kills all processes" gone "$user_dir/pid"
status 125 "leftover process" measure -- sh -c 'setsid sleep 30 >/dev/null 2>&1 & echo $! >"$1"' sh "$user_dir/pid"
ok "leftover process killed" gone "$user_dir/pid"
ok "no result after leftovers" no_result

launch
for signal in TERM KILL; do
    as_user rm -f "$user_dir/pid"
    "${LAUNCH[@]}" --output "$out" --order 1 --cores multi -- sh -c 'echo $$ >"$1"; exec sleep 30' sh "$user_dir/pid" 2>/dev/null &
    rapl_pid=$!
    wait_for "$user_dir/pid"
    # env replaces itself with rapl, so $! is the process id of rapl.
    kill -"$signal" "$rapl_pid"
    code=0
    wait "$rapl_pid" 2>/dev/null || code=$?
    ok "SIG$signal ends rapl (exit $code)" test "$code" = "$([[ $signal == TERM ]] && echo 143 || echo 137)"
    ok "SIG$signal: the command is gone" gone "$user_dir/pid"
    for _ in {1..200}; do no_cgroup && break; sleep 0.01; done
    ok "SIG$signal: the cgroup is removed" no_cgroup
    ok "SIG$signal: the lock is released" idle
done

as_user rm -f "$user_dir/pid"
launch
"${LAUNCH[@]}" --output "$out" --order 1 --cores multi -- sh -c 'trap "" TERM; echo $$ >"$1"; sleep 30' sh "$user_dir/pid" 2>/dev/null &
rapl_pid=$!
wait_for "$user_dir/pid"
kill -TERM "$rapl_pid"
code=0
wait "$rapl_pid" || code=$?
ok "a command that ignores SIGTERM is killed (exit $code)" test "$code" = 143
ok "ignoring command is gone" gone "$user_dir/pid"

### Janitor: outside the cgroup of rapl, signals blocked, survives when that cgroup is killed
reset
mkdir "$launcher"
as_user rm -f "$user_dir/pid"
launch
sh -c 'echo $$ >"$1/cgroup.procs"; shift; exec "$@"' sh "$launcher" "${LAUNCH[@]}" --output "$out" --order 1 \
    --cores multi -- sh -c 'echo $$ >"$1"; exec sleep 30' sh "$user_dir/pid" 2>/dev/null &
rapl_pid=$!
wait_for "$user_dir/pid"
ok "only rapl is left in its cgroup" test "$(tr '\n' ' ' <"$launcher/cgroup.procs")" = "$rapl_pid "
home=$janitor_home
[[ $mode != root ]] || home=$parent
janitor_pid=
while read -r pid; do
    [[ $pid != "$rapl_pid" && $(tr '\0' ' ' 2>/dev/null <"/proc/$pid/cmdline") == *"$user_dir"* ]] && janitor_pid=$pid
done <"$home/cgroup.procs"
ok "the janitor moved to its own cgroup" test -n "$janitor_pid"
if [[ -n $janitor_pid ]]; then
    kill -TERM "$janitor_pid"
    sleep 0.05
    ok "the janitor ignores signals" test -e "/proc/$janitor_pid"
fi
echo 1 >"$launcher/cgroup.kill"
wait "$rapl_pid" 2>/dev/null
ok "killing the cgroup of rapl kills the command" gone "$user_dir/pid"
for _ in {1..200}; do no_cgroup && break; sleep 0.01; done
ok "the janitor still removes the cgroup" no_cgroup
ok "the janitor releases the lock" idle

### Hard deadline: the command stops rapl, so only the janitor can end the run
reset
as_user rm -f "$user_dir/pid"
launch
status 137 "deadline" env RAPL_TEST_JANITOR_GRACE_MS=500 "${LAUNCH[@]:1}" --output "$out" --order 1 --cores multi \
    --timeout 1 -- sh -c 'echo $$ >"$1"; kill -STOP $PPID; exec sleep 30' sh "$user_dir/pid"
ok "deadline kills the command" gone "$user_dir/pid"
for _ in {1..200}; do no_cgroup && break; sleep 0.01; done
ok "deadline removes the cgroup" no_cgroup
ok "deadline releases the lock" idle
ok "deadline leaves no result" no_result

### Limits
reset
limits='g=/sys/fs/cgroup$(sed -n "s/^0:://p" /proc/self/cgroup); cat $g/memory.max $g/memory.swap.max $g/pids.max'
status 0 "limits" measure -- sh -c "$limits"
ok "fixed limits" test "$(tr '\n' ' ' <"$log/stdout")" = '8589934592 0 4096 '
as_user rm -f "$out"
launch
status 125 "memory limit" env RAPL_TEST_MEMORY_MAX=33554432 "${LAUNCH[@]:1}" --output "$out" --order 1 \
    --cores multi -- sh -c '{ head -c 67108864 /dev/zero; sleep 0.3; } | tail >/dev/null; true'
ok "memory limit is named" grep -q 'memory limit' "$log/stderr"
ok "no result beyond the memory limit" no_result
launch
env RAPL_TEST_PIDS_MAX=3 "${LAUNCH[@]:1}" --output "$out" --order 1 --cores multi -- \
    sh -c 'for i in 1 2 3 4 5 6; do sleep 0.2 & done; wait' >"$log/stdout" 2>"$log/stderr"
ok "process limit is named" grep -q 'process limit' "$log/stderr"
ok "no result beyond the process limit" no_result
ok "nothing left after the limits" no_cgroup

### One run at a time
reset
as_user rm -f "$user_dir/pid"
launch
"${LAUNCH[@]}" --output "$out" --order 1 --cores multi -- sh -c 'echo $$ >"$1"; exec sleep 30' sh "$user_dir/pid" \
    2>/dev/null &
rapl_pid=$!
wait_for "$user_dir/pid"
status 125 "second run" raw --output "$user_dir/second.json" --order 2 --cores multi -- true
ok "the second run is explained" grep -q 'another run is active' "$log/stderr"
ok "the second run writes nothing" as_user test ! -e "$user_dir/second.json"
ok "the first run is still alive" test -e "/proc/$rapl_pid"
kill -TERM "$rapl_pid"
wait "$rapl_pid" 2>/dev/null
ok "the lock is free again" idle
status 0 "next run" measure -- true
chmod 0644 "$tmp/lock"
status 125 "a lock file others can open" measure -- true
chmod 0600 "$tmp/lock"

### Signals during the setup and the mask of the command
reset
launch
status 143 "signal during the setup" env RAPL_TEST_INTERRUPT_SETUP=1 "${LAUNCH[@]:1}" --output "$out" --order 1 \
    --cores multi -- sh -c 'echo started'
ok "the signal is handled, not fatal" grep -q 'interrupted by signal 15' "$log/stderr"
ok "the command was not started" test ! -s "$log/stdout"
ok "no result after the signal" no_result
ok "no cgroup after the signal" no_cgroup
status 0 "signal mask" measure -- grep '^SigBlk' /proc/self/status
ok "the command gets the caller's signal mask" test "$(<"$log/stdout")" = "$(grep '^SigBlk' /proc/self/status)"

### CPU time and memory
reset
status 0 "busy loop" measure -- sh -c 'i=0; while [ $i -lt 400000 ]; do i=$((i+1)); done'
ok "CPU time of one busy core" value '.runs[0] | .cpuUtilization > 0.6 and .cpuUtilization < 1.2 and .cpuTimeUs > 10000'
as_user rm -f "$out"
status 0 "allocation" measure -- sh -c '{ head -c 67108864 /dev/zero; sleep 0.3; } | tail >/dev/null'
ok "peak and average memory" value '.runs[0] | .memoryPeakBytes >= 67108864 and .memoryPeakBytes < 100663296
    and .memoryAverageBytes > 1048576 and .memoryAverageBytes <= .memoryPeakBytes'

### Cores
affinity='grep Cpus_allowed_list /proc/self/status; sh -c "grep Cpus_allowed_list /proc/self/status"'
as_user rm -f "$out"
status 0 "single" raw --output "$out" --order 1 --cores single --cpu 0 -- sh -c "$affinity"
ok "the whole tree is pinned to CPU 0" test "$(awk '{print $2}' "$log/stdout" | tr '\n' ' ')" = '0 0 '
ok "single records its CPU" value '.runs[0] | .cores == "single" and .cpus == [0] and .frequencyKHz == 2000000'
as_user rm -f "$out"
status 0 "multi" measure -- sh -c "$affinity"
ok "multi adds no restriction" test "$(awk '{print $2}' "$log/stdout" | sort -u)" = \
    "$(awk '/Cpus_allowed_list/ {print $2}' /proc/self/status)"
ok "multi records all allowed CPUs" value ".runs[0].cpus | length == $(nproc)"
if [[ $mode == root ]]; then
    as_user rm -f "$out"
    status 0 "widen" raw --output "$out" --order 1 --cores single --cpu 0 -- \
        sh -c 'taskset -pc 0-1 $$ >/dev/null 2>&1; grep Cpus_allowed_list /proc/self/status'
    ok "the command cannot widen its CPUs" test "$(awk '{print $2}' "$log/stdout")" = 0
fi
status 125 "offline CPU" raw --output "$user_dir/o" --order 1 --cores single --cpu 7 -- true

### The command gets nothing from rapl
reset
status 0 "descriptors" measure -- sh -c 'ls /proc/$$/fd; :'
ok "only the standard streams" test "$(tr '\n' ' ' <"$log/stdout")" = '0 1 2 '
as_user rm -f "$out"
status 0 "no new privileges" measure -- grep -E '^(NoNewPrivs|CapEff|CapPrm|CapAmb):' /proc/self/status
ok "no privileges" test "$(awk '{print $2}' "$log/stdout" | tr '\n' ' ')" = \
    '0000000000000000 0000000000000000 0000000000000000 1 '

### Output file
reset
as_user sh -c 'echo keep >"$1"' sh "$out"
status 125 "existing output" measure -- true
ok "existing file unchanged" test "$(as_user cat "$out")" = keep
as_user rm -f "$out"
as_user ln -s "$user_dir/target" "$out"
status 125 "output symlink" measure -- true
ok "symlink not followed" test ! -e "$user_dir/target"
as_user rm -f "$out"
status 125 "output created by the command" measure -- sh -c 'echo forged >"$1"' sh "$out"
ok "forged result is not overwritten" test "$(as_user cat "$out")" = forged

### Hostile and missing kernel data
reset
put /proc/cpuinfo $'model name\t: A "quoted" \\ name\twith tab\nmicrocode\t: 0x1'
status 0 "hostile CPU name" measure -- true
ok "escaping" value '.machine.cpuModel == "A \"quoted\" \\ name\twith tab"'
as_user rm -f "$out"
put /proc/cpuinfo $'model name\t: bad \xff byte\nmicrocode\t: 0x1'
status 125 "invalid UTF-8" measure -- true
ok "no result for invalid text" no_result
reset
put /proc/cpuinfo $'model name\t: Fake CPU'
status 125 "no microcode" measure -- true
reset
put /sys/class/powercap/intel-rapl:0/name psys
status 125 "no package domain" measure -- true
reset
put /sys/class/powercap/intel-rapl:0:0/name '"},"x'
status 125 "hostile domain name" measure -- true
reset
rm "$fake/sys/class/hwmon/hwmon1/name"
status 125 "no temperature sensor" measure -- true
reset
rm -r "$fake/sys/class/powercap"
status 125 "no powercap" measure -- true
ok "nothing left" no_cgroup

### Command line
status 0 "help" "$rapl" --help
status 0 "version" "$rapl" --version
for arguments in "" "--output x --order 1 -- true" "--output x --order 0 --cores multi -- true" \
    "--output x --order 1 --cores single -- true" "--output x --order 1 --cores multi --cpu 0 -- true" \
    "--output x --order 1 --cores single --cpu -1 -- true" "--output x --order 1 --cores multi" \
    "--output x --order 1 --cores multi --" "--output x --order 1 --order 2 --cores multi -- true" \
    "--output x --order 1 --cores multi --timeout 0 -- true" "--bogus -- true"; do
    # Word splitting builds the argument list.
    # shellcheck disable=SC2086
    status 125 "usage: $arguments" "$rapl" $arguments
done

### Release binary
ok "the release binary has no test overrides" test "$(grep -c RAPL_TEST "$release")" = 0
ok "the release binary is static" sh -c '! readelf -lW "$1" | grep -q INTERP' sh "$release"

### Secure execution: a setgid copy needs no root, only a second group of the user
if [[ $mode != root ]]; then
    second=
    for group in $(id -G); do
        [[ $group == "$(id -g)" ]] || second=$group
    done
    if [[ -n $second ]] && ! nosuid "$tmp"; then
        cp "$release" "$tmp/setgid-rapl"
        chgrp "$second" "$tmp/setgid-rapl"
        chmod 2755 "$tmp/setgid-rapl"
        status 125 "setgid installation" "$tmp/setgid-rapl" --output "$out" --order 1 --cores multi -- true
        ok "setgid refusal is explicit" grep -q 'file capability installations' "$log/stderr"
        rm -f "$tmp/setgid-rapl"
    else
        echo "integration: SKIPPED the setgid refusal (no second group, or nosuid)" >&2
    fi
fi

### Privileges
if [[ $mode == root ]]; then
    reset
    group=$SUDO_GID
    status 0 "dropped ids" measure -- sh -c 'id -u; id -g; id -G; echo "$HOME"'
    ok "runs as the calling user without other groups" test "$(tr '\n' ' ' <"$log/stdout")" = \
        "$user $group $group $(getent passwd "$user" | cut -d: -f6) "
    ok "the result belongs to the user" test "$(stat -c %u "$out")" = "$user"
    as_user rm -f "$out"
    status 125 "sudo from root" env SUDO_UID=0 "$rapl" --output "$out" --order 1 --cores multi -- true
    status 125 "no SUDO_UID" env -u SUDO_UID "$rapl" --output "$out" --order 1 --cores multi -- true
    status 125 "bad SUDO_UID" env SUDO_UID=-1 "$rapl" --output "$out" --order 1 --cores multi -- true
    status 125 "bad SUDO_GID" env SUDO_GID=0 "$rapl" --output "$out" --order 1 --cores multi -- true
    if nosuid "$tmp"; then
        ok "/var/tmp is mounted nosuid, so the setuid refusal cannot be tested" false
    else
        # Only the group of the caller can reach the copy, and it exists only for this check.
        install -d -o root -g "$group" -m 0710 "$tmp/setuid"
        install -o root -g root -m 4755 "$release" "$tmp/setuid/rapl"
        status 125 "setuid installation" as_user "$tmp/setuid/rapl" --output "$out" --order 1 --cores multi -- true
        ok "setuid refusal is explicit" grep -q setuid "$log/stderr"
        rm -f -- "$tmp/setuid/rapl"
    fi
fi

if ((failures > 0)); then
    echo "integration ($mode): $failures failed" >&2
    exit 1
fi
echo "integration ($mode): ok"

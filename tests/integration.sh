#!/usr/bin/env bash
# Runs the test binary against a fake sysfs and real cgroups. "root" also tests dropping privileges.
# Commands for `sh -c` are single-quoted on purpose.
# shellcheck disable=SC2016
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.." || exit 1

mode=${1:-user}
repo=$PWD
rapl=$repo/build/test/rapl-test
jq=$repo/.toolchains/jq/jq
[[ -x $rapl && -x $jq ]] || { echo "integration: run 'just install test' first" >&2; exit 1; }
failures=0

if [[ $mode == root ]]; then
    [[ $EUID == 0 && ${SUDO_UID:-0} != 0 ]] || { echo "integration: run with sudo from an unprivileged user" >&2; exit 1; }
    parent=/sys/fs/cgroup
    user=$SUDO_UID
else
    [[ $EUID != 0 ]] || { echo "integration: run as an unprivileged user, or use 'just test-root'" >&2; exit 1; }
    own=$(sed -n 's/^0:://p' /proc/self/cgroup)
    parent=/sys/fs/cgroup${own%/*}
    user=$EUID
    if [[ ! -w $parent || ! -w $parent/cgroup.procs ]] || ! grep -qw memory "$parent/cgroup.subtree_control"; then
        echo "integration: SKIPPED, no cgroup is delegated to this user (covered by 'just test-root')" >&2
        exit 0
    fi
fi

tmp=$(mktemp -d "$repo/build/test/tmp.XXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
fake=$tmp/root
out=$tmp/result.json

put() { mkdir -p "$(dirname "$fake$1")" && printf '%s\n' "$2" >"$fake$1"; }

# Counters have a fixed width, so a running rapl never reads a half written value.
counter() { printf '%020d\n' "$2" 1<>"$fake/sys/class/powercap/$1/energy_uj"; }

reset() {
    rm -rf -- "$fake" "$out"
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
    chown -R "$user" "$tmp"
}

# rapl with the fake tree; the caller passes all options. LAUNCH is the command prefix for it.
launch() {
    LAUNCH=(env ASAN_OPTIONS=detect_leaks=0 RAPL_TEST_ROOT="$fake" RAPL_TEST_CGROUP="$parent"
        RAPL_TEST_CACHE_MISSES=42)
    [[ $mode == root ]] || LAUNCH+=(RAPL_TEST_AFFINITY_ONLY=1)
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
    "$@" >"$tmp/stdout" 2>"$tmp/stderr" || actual=$?
    if [[ $actual != "$expected" ]]; then
        echo "FAIL: $what: exit $actual, expected $expected" >&2
        sed 's/^/    /' "$tmp/stderr" >&2
        failures=$((failures + 1))
    fi
}

value() { "$jq" -e "$1" "$out" >/dev/null; }
no_result() { [[ ! -e $out ]]; }
no_cgroup() { ! compgen -G "$parent/rapl-*" >/dev/null; }
gone() { # pid file
    local pid
    pid=$(<"$1")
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
    "$jq" --arg c "$zero" --arg d "sha256:$digest" '
        .key += {task: "t", taskVersion: "1.0.0", language: "c", variant: "v", toolchainVersion: "14",
                 toolchainDigest: $d, size: "S", profile: "cold-multi", machineId: "m"}
        | . + {sources: {languageCommit: $c, pipelines: "0.1.0", samples: "0.1.0"},
               idle: {energyUj: 0, durationNs: 1},
               reference: {before: {energyUj: 0, durationNs: 1}, after: {energyUj: 0, durationNs: 1}}}' \
        "$out" | "$jq" -e --slurpfile schema schemas/result.schema.json -f tests/validate.jq >/dev/null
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
printf 'echo shell\n' >"$tmp/script"
chmod 755 "$tmp/script"
status 126 "no shell fallback" measure -- "$tmp/script"
status 126 "not executable" measure -- /etc/passwd
ok "no result for failures" no_result
ok "cgroups removed after failures" no_cgroup
status 0 "arguments are passed unchanged" measure -- printf '%s|' '$(id)' '; id' 'a b' '*' --cores
ok "argument text" test "$(<"$tmp/stdout")" = '$(id)|; id|a b|*|--cores|'

### Processes
reset
status 124 "timeout" measure --timeout 1 -- sh -c 'sleep 30 & echo $! >"$1"; wait' sh "$tmp/pid"
ok "timeout kills all processes" gone "$tmp/pid"
status 125 "leftover process" measure -- sh -c 'setsid sleep 30 >/dev/null 2>&1 & echo $! >"$1"' sh "$tmp/pid"
ok "leftover process killed" gone "$tmp/pid"
ok "no result after leftovers" no_result

launch
for signal in TERM KILL; do
    rm -f "$tmp/pid"
    "${LAUNCH[@]}" --output "$out" --order 1 --cores multi -- sh -c 'echo $$ >"$1"; exec sleep 30' sh "$tmp/pid" 2>/dev/null &
    rapl_pid=$!
    wait_for "$tmp/pid"
    # env replaces itself with rapl, so $! is the process id of rapl.
    kill -"$signal" "$rapl_pid"
    code=0
    wait "$rapl_pid" 2>/dev/null || code=$?
    ok "SIG$signal ends rapl (exit $code)" test "$code" = "$([[ $signal == TERM ]] && echo 143 || echo 137)"
    ok "SIG$signal: the command is gone" gone "$tmp/pid"
    for _ in {1..200}; do no_cgroup && break; sleep 0.01; done
    ok "SIG$signal: the cgroup is removed" no_cgroup
done

rm -f "$tmp/pid"
launch
"${LAUNCH[@]}" --output "$out" --order 1 --cores multi -- sh -c 'trap "" TERM; echo $$ >"$1"; sleep 30' sh "$tmp/pid" 2>/dev/null &
rapl_pid=$!
wait_for "$tmp/pid"
kill -TERM "$rapl_pid"
code=0
wait "$rapl_pid" || code=$?
ok "a command that ignores SIGTERM is killed (exit $code)" test "$code" = 143
ok "ignoring command is gone" gone "$tmp/pid"

### CPU time and memory
reset
status 0 "busy loop" measure -- sh -c 'i=0; while [ $i -lt 400000 ]; do i=$((i+1)); done'
ok "CPU time of one busy core" value '.runs[0] | .cpuUtilization > 0.6 and .cpuUtilization < 1.2 and .cpuTimeUs > 10000'
rm -f "$out"
status 0 "allocation" measure -- sh -c '{ head -c 67108864 /dev/zero; sleep 0.3; } | tail >/dev/null'
ok "peak and average memory" value '.runs[0] | .memoryPeakBytes >= 67108864 and .memoryPeakBytes < 100663296
    and .memoryAverageBytes > 1048576 and .memoryAverageBytes <= .memoryPeakBytes'

### Cores
affinity='grep Cpus_allowed_list /proc/self/status; sh -c "grep Cpus_allowed_list /proc/self/status"'
rm -f "$out"
status 0 "single" raw --output "$out" --order 1 --cores single --cpu 0 -- sh -c "$affinity"
ok "the whole tree is pinned to CPU 0" test "$(awk '{print $2}' "$tmp/stdout" | tr '\n' ' ')" = '0 0 '
ok "single records its CPU" value '.runs[0] | .cores == "single" and .cpus == [0] and .frequencyKHz == 2000000'
rm -f "$out"
status 0 "multi" measure -- sh -c "$affinity"
ok "multi adds no restriction" test "$(awk '{print $2}' "$tmp/stdout" | sort -u)" = \
    "$(awk '/Cpus_allowed_list/ {print $2}' /proc/self/status)"
ok "multi records all allowed CPUs" value ".runs[0].cpus | length == $(nproc)"
if [[ $mode == root ]]; then
    rm -f "$out"
    status 0 "widen" raw --output "$out" --order 1 --cores single --cpu 0 -- \
        sh -c 'taskset -pc 0-1 $$ >/dev/null 2>&1; grep Cpus_allowed_list /proc/self/status'
    ok "the command cannot widen its CPUs" test "$(awk '{print $2}' "$tmp/stdout")" = 0
fi
status 125 "offline CPU" raw --output "$tmp/o" --order 1 --cores single --cpu 7 -- true

### The command gets nothing from rapl
reset
status 0 "descriptors" measure -- sh -c 'ls /proc/$$/fd; :'
ok "only the standard streams" test "$(tr '\n' ' ' <"$tmp/stdout")" = '0 1 2 '
rm -f "$out"
status 0 "no new privileges" measure -- grep -E '^(NoNewPrivs|CapEff|CapPrm|CapAmb):' /proc/self/status
ok "no privileges" test "$(awk '{print $2}' "$tmp/stdout" | tr '\n' ' ')" = \
    '0000000000000000 0000000000000000 0000000000000000 1 '

### Output file
reset
echo keep >"$out"
status 125 "existing output" measure -- true
ok "existing file unchanged" test "$(<"$out")" = keep
rm -f "$out"
ln -s "$tmp/target" "$out"
status 125 "output symlink" measure -- true
ok "symlink not followed" test ! -e "$tmp/target"
rm -f "$out"
status 125 "output created by the command" measure -- sh -c 'echo forged >"$1"' sh "$out"
ok "forged result is not overwritten" test "$(<"$out")" = forged

### Hostile and missing kernel data
reset
put /proc/cpuinfo $'model name\t: A "quoted" \\ name\twith tab\nmicrocode\t: 0x1'
status 0 "hostile CPU name" measure -- true
ok "escaping" value '.machine.cpuModel == "A \"quoted\" \\ name\twith tab"'
rm -f "$out"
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
ok "the release binary has no test overrides" test "$(grep -c RAPL_TEST build/release/rapl)" = 0
ok "the release binary is static" sh -c '! readelf -lW build/release/rapl | grep -q INTERP'

### Privileges
if [[ $mode == root ]]; then
    reset
    group=$SUDO_GID
    status 0 "dropped ids" measure -- sh -c 'id -u; id -g; id -G; echo "$HOME"'
    ok "runs as the calling user without other groups" test "$(tr '\n' ' ' <"$tmp/stdout")" = \
        "$user $group $group $(getent passwd "$user" | cut -d: -f6) "
    ok "the result belongs to the user" test "$(stat -c %u "$out")" = "$user"
    rm -f "$out"
    status 125 "sudo from root" env SUDO_UID=0 "$rapl" --output "$out" --order 1 --cores multi -- true
    status 125 "no SUDO_UID" env -u SUDO_UID "$rapl" --output "$out" --order 1 --cores multi -- true
    status 125 "bad SUDO_UID" env SUDO_UID=-1 "$rapl" --output "$out" --order 1 --cores multi -- true
    status 125 "bad SUDO_GID" env SUDO_GID=0 "$rapl" --output "$out" --order 1 --cores multi -- true
    cp build/release/rapl "$tmp/rapl-setuid"
    chown root:root "$tmp/rapl-setuid"
    chmod 4755 "$tmp/rapl-setuid"
    chmod 755 "$tmp"
    status 125 "setuid installation" setpriv --reuid="$user" --regid="$group" --clear-groups \
        "$tmp/rapl-setuid" --output "$out" --order 1 --cores multi -- true
    ok "setuid refusal is explicit" grep -q setuid "$tmp/stderr"
    rm -f "$tmp/rapl-setuid"
fi

if ((failures > 0)); then
    echo "integration ($mode): $failures failed" >&2
    exit 1
fi
echo "integration ($mode): ok"

#!/usr/bin/env bash
# Synthetic good and bad documents against schemas/result.schema.json.
# jq programs are single-quoted on purpose.
# shellcheck disable=SC2016
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.." || exit 1
jq=$PWD/.toolchains/jq/jq
failures=0

printf -v zero '%040d' 0
printf -v sha256 '%064d' 0
printf -v sha512 '%0128d' 0
good=$("$jq" -n --arg c "$zero" --arg d "sha512:$sha512" '
    {schema: "0.2.0",
     key: {task: "t", taskVersion: "1.0.0", language: "c", variant: "v", toolchainVersion: "14",
           toolchainDigest: $d, size: "S", profile: "cold-single", raplVersion: "0.1.0", machineId: "m"},
     machine: {cpuModel: "Example CPU", microcode: "0x1", kernel: "6.0"},
     sources: {languageCommit: $c, pipelines: "0.1.0", samples: "0.1.0"},
     idle: {energyUj: 0, durationNs: 1},
     reference: {before: {energyUj: 0, durationNs: 1}, after: {energyUj: 0, durationNs: 1}},
     runs: [{order: 1, startedAt: "2000-01-01T00:00:00.000000001Z", cores: "single", cpus: [2],
             energyUj: {"package-0": 1}, durationNs: 1, cpuTimeUs: 0, cpuUtilization: 0.5, memoryPeakBytes: 1,
             memoryAverageBytes: 1, cacheMisses: 0, temperatureMilliC: 1, frequencyKHz: 1}]}')

expect() { # valid|invalid description jq-change
    local actual=invalid
    if "$jq" "$3" <<<"$good" | "$jq" -e --slurpfile schema schemas/result.schema.json -f tests/validate.jq \
        >/dev/null 2>&1; then
        actual=valid
    fi
    if [[ $actual != "$1" ]]; then
        echo "FAIL: schema: $2 should be $1" >&2
        failures=$((failures + 1))
    fi
}

expect valid "the sample" .
expect valid "an image digest" ".key.toolchainDigest = \"sha256:$sha256\""
expect valid "several CPUs" '.runs[0] |= (.cores = "multi" | .cpus = [0, 1, 11])'
expect invalid "the removed imageDigest" ".key.imageDigest = \"sha256:$sha256\""
expect invalid "no toolchainDigest" 'del(.key.toolchainDigest)'
expect invalid "a short digest" '.key.toolchainDigest = "sha256:00"'
expect invalid "an unknown digest type" ".key.toolchainDigest = \"md5:$sha256\""
expect invalid "a digest with a newline" '.key.toolchainDigest += "\n"'
expect invalid "the old version" '.schema = "0.1.0"'
expect invalid "no cores" 'del(.runs[0].cores)'
expect invalid "no cpus" 'del(.runs[0].cpus)'
expect invalid "unknown cores" '.runs[0].cores = "dual"'
expect invalid "empty cpus" '.runs[0].cpus = []'
expect invalid "a repeated CPU" '.runs[0].cpus = [1, 1]'
expect invalid "a negative CPU" '.runs[0].cpus = [-1]'
expect invalid "a CPU out of range" '.runs[0].cpus = [1024]'
expect invalid "a fractional CPU" '.runs[0].cpus = [1.5]'
expect invalid "a negative energy" '.runs[0].energyUj."package-0" = -1'
expect invalid "no package energy" '.runs[0].energyUj = {core: 1}'
expect invalid "an unknown field" '.extra = 1'

((failures == 0)) || exit 1
echo "schema: ok"

#!/usr/bin/env bash
# Download the pinned tools into .toolchains/. Pins: joulemark/.github templates/scripts/bootstrap.sh.
set -euo pipefail

fetch() { # name url sha256 file
    local dir=.toolchains/$1 file=.toolchains/$1/$4
    mkdir -p "$dir"
    echo "$3  $file" | sha256sum -c --status 2>/dev/null && return 0
    curl -fsSL --proto '=https' -o "$file.download" "$2"
    echo "$3  $file.download" | sha256sum -c --status || { echo "bootstrap: checksum mismatch for $1" >&2; exit 1; }
    chmod +x "$file.download"
    mv "$file.download" "$file"
}

fetch jq https://github.com/jqlang/jq/releases/download/jq-1.8.2/jq-linux-amd64 \
    b1c22172dd303f3be49e935aa56aa48a8b7a46e0bc838b4997d3bb451495870f jq
fetch shellcheck https://github.com/koalaman/shellcheck/releases/download/v0.12.0/shellcheck-v0.12.0.linux.x86_64.tar.gz \
    11b3672390576d2dc9d7172d52d51a90f917100b07e0f840a1a96bcc6bc9294e shellcheck.tar.gz
tar -xzf .toolchains/shellcheck/shellcheck.tar.gz -C .toolchains/shellcheck --strip-components=1

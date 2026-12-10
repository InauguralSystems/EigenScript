#!/usr/bin/env bash
# Linux amd64 workers use the same actionlint for the shard-addition fixture.
set -euo pipefail
dest=${1:?usage: install_ci_actionlint.sh BIN_DIRECTORY}
version=1.7.12
sha256=8aca8db96f1b94770f1b0d72b6dddcb1ebb8123cb3712530b08cc387b349a3d8
archive="actionlint_${version}_linux_amd64.tar.gz"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl -fsSL --retry 2 --max-time 60 --retry-max-time 180 \
    "https://github.com/rhysd/actionlint/releases/download/v$version/$archive" -o "$tmp/$archive"
(cd "$tmp" && echo "$sha256  $archive" | sha256sum -c -)
tar -xzf "$tmp/$archive" -C "$tmp" actionlint
mkdir -p "$dest"
install -m 755 "$tmp/actionlint" "$dest/actionlint"

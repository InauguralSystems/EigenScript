#!/usr/bin/env bash
# Refresh the entire lock in one checkout. The caller supplies a unique GHCR
# tag and logs in once; CI and Codespaces consume only the resulting digest.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
tag=${1:?usage: refresh_dev_image.sh UNIQUE_TAG}
if [[ ! "$tag" =~ ^[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}$ ]]; then
    echo 'invalid dev image update tag' >&2
    exit 2
fi
image=ghcr.io/inauguralsystems/eigenscript-dev
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
base=$(docker buildx imagetools inspect debian:stable --format '{{json .Manifest.Digest}}' |
    jq -er 'select(test("^sha256:[0-9a-f]{64}$"))')
python3 - "$base" "$work/Dockerfile" <<'PY'
from pathlib import Path
import re
import sys

recipe = Path(".devcontainer/Dockerfile").read_text()
recipe, changed = re.subn(r"^FROM debian:stable@sha256:[a-f0-9]{64}$",
                          f"FROM debian:stable@{sys.argv[1]}", recipe, flags=re.M)
if changed != 1:
    sys.exit("expected a single digest-pinned debian:stable base")
Path(sys.argv[2]).write_text(recipe)
PY

# The apt commands deliberately see today's packages here. --no-cache avoids
# publishing last week's toolchain when the tag still has the same base.
docker buildx build --platform linux/amd64 --no-cache --pull --push \
    --file "$work/Dockerfile" --tag "$image:$tag" --metadata-file "$work/build.json" .
digest=$(jq -er '."containerimage.digest" | select(test("^sha256:[0-9a-f]{64}$"))' "$work/build.json")
ref="$image@$digest"
docker pull --platform linux/amd64 "$ref"
docker run --pull=never --platform linux/amd64 --network=none --rm -e LC_ALL=C \
    "$ref" dpkg-query -W > "$work/packages"
test -s "$work/packages"

cp "$work/Dockerfile" .devcontainer/Dockerfile
printf 'services:\n  app:\n    image: %s\n' "$ref" > .devcontainer/image.yml
cp "$work/packages" tools/dev_image_packages.txt
python3 tools/dev_image_lock.py inputs > "$work/inputs"
cp "$work/inputs" tools/dev_image_inputs.json
python3 tools/dev_image_lock.py check
echo "Prepared $ref based on debian:stable@$base"

#!/bin/sh
# RamkolFX
# Copyright (C) 2026 Roman Levin (Coldsteel48)
#
# This file is part of RamkolFX, dual-licensed under the GNU General
# Public License v3.0 (see LICENSE) or a separate commercial license
# (see LICENSE-COMMERCIAL.md). Contributions are accepted only under the
# terms of the Contributor License Agreement (see CLA.md).
#
# Downloads Auto-detect's Accurate model (EfficientAT mn40_as, ~280 MB) into
# data/models/, where the daemon finds it in a build tree and from where
# `cmake --install` installs it. It is too big for the repository, so it is
# a release asset; see data/models/README.md. The checksum is checked before
# the file is put in place.
#
# usage: tools/model/fetch_accurate_model.sh [DEST_DIR]   (default: data/models)
set -eu

URL="https://github.com/Coldsteel48/RamkolFX/releases/download/models-1/audio_classifier_accurate.onnx"
SHA256="37445bf97d03811521fd5e8976f120c485b665782f9cc6a138ec4c17f0dfb6f6"
NAME="audio_classifier_accurate.onnx"

repo=$(cd "$(dirname "$0")/../.." && pwd)
dest=${1:-"$repo/data/models"}
[ -d "$dest" ] || { echo "error: $dest is not a directory" >&2; exit 1; }

if [ -f "$dest/$NAME" ] && echo "$SHA256  $dest/$NAME" | sha256sum -c --status; then
    echo "$dest/$NAME is already there"
    exit 0
fi

tmp="$dest/.$NAME.part"
trap 'rm -f "$tmp"' EXIT
echo "downloading $URL"
curl -fL --retry 3 -o "$tmp" "$URL"
if ! echo "$SHA256  $tmp" | sha256sum -c --status; then
    echo "error: checksum mismatch for $URL" >&2
    exit 1
fi
mv "$tmp" "$dest/$NAME"
trap - EXIT
echo "installed $dest/$NAME"

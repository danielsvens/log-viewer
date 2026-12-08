#!/bin/sh
set -eu

source=$1
destination=$2/raven
for file in LICENSE NOTICE THIRD_PARTY.md third_party/stb/LICENSE third_party/nanosvg/LICENSE.txt \
            third_party/roboto/LICENSE third_party/roboto-mono/LICENSE third_party/wayland-protocols/COPYING; do
  mkdir -p "$(dirname "$destination/$file")"
  cp "$source/$file" "$destination/$file"
done

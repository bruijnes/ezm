#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Deep Media
#
# Zips the sources of HEAD for a build elsewhere (e.g. on Windows), with the file
# BUILD_NUMBER (the number of commits) that CMake makes the version's third part of.
#
#   tools/source-archive.sh <out.zip>
set -euo pipefail
out="${1:?usage: tools/source-archive.sh <out.zip>}"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
count="$(git -C "$repo" rev-list --count HEAD)"
git -C "$repo" archive --format=zip --add-virtual-file="BUILD_NUMBER:$count"$'\n' -o "$out" HEAD
echo "$out: build $count"

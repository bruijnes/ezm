#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Deep Media
#
# Builds EZM-Setup-<version>.exe with NSIS (makensis, also on Linux) from a Windows
# Release build. See installer/README.md.
#
#   installer/build-installer.sh --build-dir <cmake build dir> [--config Release] [options]
#   installer/build-installer.sh --from-dir <folder with the artefacts> [options]
#
# --from-dir holds: EZM.exe, EZMCamera.dll, browser-extension/, "EZM Voice Strip.vst3/",
# "EZM Arena Voice.vst3/", "EZM Reverb.vst3/", ezm-driver-install.exe and optionally ezm.ico (else made from
# assets/icon/ezm.svg).
#
# Options:
#   --driver-dir <dir>  EZMVirtualAudio.inf/.sys/.cat and package.cer: adds the optional
#                       driver component (left out without it)
#   --version <x.y.z>   the version (default: EZM.exe's own, else 0.2.<commits> of this checkout)
#   --build "<stamp>"   build stamp for the registry ("2026-12-11 10:00 abc1234"); default:
#                       the commit date and hash of this checkout
#   --out <dir>         where the installer goes (default: installer/out)
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/.." && pwd)"
build_dir="" config="Release" from_dir="" driver_dir="" stamp="" version="" out="$here/out"

while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir) build_dir="$2"; shift 2 ;;
        --config) config="$2"; shift 2 ;;
        --from-dir) from_dir="$2"; shift 2 ;;
        --driver-dir) driver_dir="$2"; shift 2 ;;
        --build) stamp="$2"; shift 2 ;;
        --version) version="$2"; shift 2 ;;
        --out) out="$2"; shift 2 ;;
        -h|--help) sed -n '5,22p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

command -v makensis >/dev/null || { echo "makensis not found (Debian/Ubuntu: apt install nsis)" >&2; exit 1; }
# Absolute: makensis resolves the paths in ezm.nsi from the script's own folder.
mkdir -p "$out" && out="$(cd "$out" && pwd)"

if [ -z "$stamp" ]; then
    stamp="$(git -C "$repo" log -1 --date=format:'%Y-%m-%d %H:%M' --format='%cd %h' 2>/dev/null || true)"
fi

# Where each artefact is in a CMake build tree (Visual Studio generator) or in --from-dir.
if [ -n "$from_dir" ]; then
    exe="$from_dir/EZM.exe"; cam="$from_dir/EZMCamera.dll"; ext="$from_dir/browser-extension"
    strip="$from_dir/EZM Voice Strip.vst3"; arena="$from_dir/EZM Arena Voice.vst3"; reverb="$from_dir/EZM Reverb.vst3"
    drvtool="$from_dir/ezm-driver-install.exe"; ico="$from_dir/ezm.ico"
elif [ -n "$build_dir" ]; then
    app="$build_dir/app/EZM_artefacts/$config"
    exe="$app/EZM.exe"; cam="$app/EZMCamera.dll"; ext="$app/browser-extension"
    strip="$build_dir/plugins/voice-strip/EZMVoiceStrip_artefacts/$config/VST3/EZM Voice Strip.vst3"
    arena="$build_dir/plugins/arena-voice/EZMArenaVoice_artefacts/$config/VST3/EZM Arena Voice.vst3"
    reverb="$build_dir/plugins/reverb/EZMReverb_artefacts/$config/VST3/EZM Reverb.vst3"
    drvtool="$build_dir/$config/ezm-driver-install.exe"; ico="$build_dir/app/EZM_artefacts/JuceLibraryCode/icon.ico"
else
    echo "give --build-dir or --from-dir" >&2; exit 2
fi
for f in "$exe" "$cam" "$drvtool"; do [ -f "$f" ] || { echo "missing: $f" >&2; exit 1; }; done

# The version EZM.exe was built as (its version resource), so that installer and app agree.
if [ -z "$version" ] && command -v strings >/dev/null; then
    version="$(strings -el "$exe" | grep -A1 -x FileVersion | sed -n 2p | tr -d '\r')"
fi
if [ -z "$version" ]; then
    base="$(sed -n 's/^set(EZM_VERSION_BASE \([0-9.]*\)).*/\1/p' "$repo/CMakeLists.txt")"
    version="$base.$(git -C "$repo" rev-list --count HEAD)"
fi
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "bad version: '$version'" >&2; exit 1; }
for d in "$ext" "$strip" "$arena" "$reverb"; do [ -d "$d" ] || { echo "missing: $d" >&2; exit 1; }; done

stage="$out/stage"
rm -rf "$stage"
mkdir -p "$stage/app" "$stage/vst3" "$stage/docs"
cp "$exe" "$cam" "$drvtool" "$stage/app/"
cp -r "$ext" "$stage/app/browser-extension"
cp -r "$strip" "$arena" "$reverb" "$stage/vst3/"
cp "$repo/LICENSE" "$repo/README.md" "$stage/docs/"
cp "$repo/camera/NOTICE.md" "$stage/docs/NOTICE.md"

defines=()
if [ -n "$driver_dir" ]; then
    mkdir -p "$stage/driver"
    for f in EZMVirtualAudio.inf EZMVirtualAudio.sys EZMVirtualAudio.cat package.cer; do
        src="$(find "$driver_dir" -maxdepth 1 -iname "$f" | head -n1)"
        [ -n "$src" ] || { echo "missing in --driver-dir: $f" >&2; exit 1; }
        cp "$src" "$stage/driver/$f"
    done
    cp "$repo/driver/EZMVirtualAudio/LICENSE" "$stage/driver/LICENSE"
    defines+=(-DHAVE_DRIVER)
fi

# Icon and the wizard's images (ImageMagick; without it the defaults of Modern UI are used).
if [ -f "$ico" ]; then
    cp "$ico" "$stage/ezm.ico"
elif command -v convert >/dev/null; then
    convert -background none "$repo/assets/icon/ezm.svg" -define icon:auto-resize=256,64,48,32,16 "$stage/ezm.ico"
else
    echo "no icon: pass --from-dir with ezm.ico or install ImageMagick" >&2; exit 1
fi
if command -v convert >/dev/null; then
    logo="$stage/logo.png"
    # The icon's largest image (rendered by JUCE from the SVG, with its gradients).
    largest="$(identify -format '%p %w\n' "$stage/ezm.ico" | sort -k2 -n | tail -n1 | cut -d' ' -f1)"
    convert "$stage/ezm.ico[$largest]" -resize 96x96 "$logo"
    # Welcome/finish side panel (164x314) and page header (150x57): EZM's dark tile colour.
    convert -size 164x314 xc:'#1c1f26' "$logo" -gravity north -geometry +0+56 -composite \
        -fill '#e6e8ec' -font DejaVu-Sans -pointsize 20 -gravity north -annotate +0+168 'EZM' \
        -fill '#8a93a3' -pointsize 11 -annotate +0+196 'Easy Mixer' \
        -type TrueColor BMP3:"$stage/wizard.bmp"
    convert -size 150x57 xc:white \( "$logo" -resize 44x44 \) -gravity east -geometry +8+0 -composite \
        -type TrueColor BMP3:"$stage/header.bmp"
    rm -f "$logo"
fi

mkdir -p "$out"
outfile="$out/EZM-Setup-$version.exe"
makensis -V2 -INPUTCHARSET UTF8 -DVERSION="$version" -DBUILD="$stamp" -DSTAGE="$stage" -DOUTFILE="$outfile" \
    "${defines[@]}" "$here/ezm.nsi"
echo "$outfile"

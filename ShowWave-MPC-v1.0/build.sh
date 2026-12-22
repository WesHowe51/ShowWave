#!/bin/sh
# build.sh - build the Show Wave MPC plugin on Linux Mint (no git, no sudo, no Docker, no Pillow/numpy needed).
#
#   ./build.sh                 # standalone MPC builds (32-bit + 64-bit ARM) + desktop (Windows/macOS) builds
#   ./build.sh --no-desktop    # standalone MPC builds only (quicker)
#   ./build.sh --test          # also render test/showwave-demo.wav after building
#
# Needs: python3 (3.9+) and the MPC Plugin SDK, downloaded as a zip from
#   https://github.com/inmusic-software/mpc-plugin-builder-sdk  (green "Code" button > Download ZIP)
# and unzipped. Tell this script where it is with SDK=..., e.g.
#   SDK=/home/wes/mpc-plugin-builder-sdk-main ./build.sh
# The first build downloads the Zig cross compiler (~50 MB) into the SDK's .sdk-tools/ (internet needed once).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
if [ -z "$SDK" ]; then SDK="$HOME/mpc-plugin-builder-sdk-main"; fi
DESKTOP="--desktop"
TEST=""
for a in "$@"; do
  case "$a" in
    --no-desktop) DESKTOP="" ;;
    --test) TEST=1 ;;
    *) echo "unknown option: $a"; exit 1 ;;
  esac
done
if [ ! -f "$SDK/tools/build.py" ]; then
  echo "MPC Plugin SDK not found at: $SDK"
  echo "Download the zip from https://github.com/inmusic-software/mpc-plugin-builder-sdk, unzip it,"
  echo "then run:  SDK=/path/to/mpc-plugin-builder-sdk-main $0"
  exit 1
fi
python3 "$SDK/tools/build.py" "$HERE/ShowWave" $DESKTOP

OUT="$HERE/ShowWave/build/Wes Howe - VST - Show Wave"
DEST="$HERE/VST2 Plugins/Wes Howe - VST - Show Wave"
rm -rf "$DEST"; mkdir -p "$HERE/VST2 Plugins"
cp -r "$OUT" "$DEST"
if [ -f "$HERE/LICENSE" ]; then cp "$HERE/LICENSE" "$DEST/LICENSE"; fi
if [ -f "$HERE/LICENSE-inMusic-SDK.txt" ]; then cp "$HERE/LICENSE-inMusic-SDK.txt" "$DEST/LICENSE-inMusic-SDK.txt"; fi
printf 'Show Wave 1.0.0\nBuilt %s\n' "$(date '+%Y-%m-%d %H:%M')" > "$DEST/VERSION.txt"

if [ -n "$TEST" ]; then
  mkdir -p "$HERE/test"
  MPC_PLUGIN_FOLDER="$OUT" "$SDK/.sdk-tools/host_sim" "$HERE/ShowWave/build/native/show-wave.so" render \
    --out "$HERE/test/showwave-demo.wav" --seconds 24 \
    --notes 0.1:48:108:5.4,0.1:52:108:5.4,6.1:53:108:5.4,6.1:57:108:5.4,12.1:48:108:5.4,12.1:55:108:5.4,18.1:50:108:4.9,18.1:57:108:4.9
fi
echo ""
echo "Done. Copy this folder to the MPC:"
echo "  $DEST"
echo "into a folder named exactly 'VST2 Plugins' at the top of an SD card / USB drive / the internal drive."

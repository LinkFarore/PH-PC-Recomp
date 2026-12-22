#!/usr/bin/env bash
# Build the PC port of Phantom Hourglass from YOUR OWN game, on Linux, in one go.
# Run it from a terminal (or double-click it and choose "Run in Terminal"):
#
#   bash BUILD-LINUX.sh ["/path/to/Phantom Hourglass (USA, Europe or Japan).nds"]
#
# Without a path it looks for your ROM next to this folder and in a roms/ folder,
# then asks with a file picker (zenity / kdialog) or in the terminal. It asks before
# installing any missing packages. Result: dist/ph-native-linux/ (double-click
# ph-native there, or ph-native-eur / ph-native-jp for Europe / Japan; put bios7.bin / bios9.bin next to it, or it
# asks for them. A raw dump of a card also needs bios7.bin next to the ROM while it builds).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
USA=4c8f52dd719918bbcd46e73a8bae8628139c1b85
ROM=${1:-}
if [ -z "$ROM" ]; then
    for d in "$HERE" "$HERE/.." "$HERE/roms" "$HERE/../roms"; do
        for f in "$d"/*.nds; do
            [ -f "$f" ] || continue
            [ "$(stat -c %s "$f")" = 67108864 ] && [ "$(sha1sum "$f" | cut -d' ' -f1)" = $USA ] && { ROM=$f; break 2; }
        done
    done
fi
if [ -z "$ROM" ]; then   # the European or Japanese release (AZEP / AZEJ: checked once it is read)
    for d in "$HERE" "$HERE/.." "$HERE/roms" "$HERE/../roms"; do
        for f in "$d"/*.nds; do
            [ -f "$f" ] || continue
            c=$(head -c 16 "$f" | tail -c 4); [ "$c" = AZEP ] || [ "$c" = AZEJ ] && { ROM=$f; break 2; }
        done
    done
fi
if [ -z "$ROM" ]; then
    if command -v zenity >/dev/null && [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
        ROM=$(zenity --file-selection --title="Your Phantom Hourglass ROM (USA, Europe or Japan)" --file-filter="DS ROM | *.nds" || true)
    elif command -v kdialog >/dev/null && [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
        ROM=$(kdialog --getopenfilename "$HOME" "*.nds" || true)
    else
        read -r -p "Path to your Phantom Hourglass .nds (USA, Europe or Japan): " ROM
    fi
fi
[ -n "$ROM" ] || { echo "No ROM chosen."; exit 1; }
exec bash "$HERE/player_build.sh" "$ROM" --linux   # (through bash: no executable bit needed)

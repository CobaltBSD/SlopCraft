#!/bin/sh
# Builds the Windows executable's icon from vanilla's window icons.
#
# Minecraft.setWindowIcon loads icons/icon_16x16.png and icons/icon_32x32.png from the asset index; this finds the
# same two objects through assets/indexes/1.12.json and packs them, unchanged, into a two-image .ico (PNG-compressed
# entries, which Windows reads since Vista). The PNGs are Mojang's and are never part of the repository, so the .ico
# is generated from the player's own game files at build time and lives only in build/.
#
# Usage: sh tools/gen/mkicon.sh ROOT OUT.ico
#   ROOT     the directory holding assets/ (the project root)
#   Exits 1 without writing OUT when the index or either PNG is missing, so the caller can build without an icon.
# POSIX sh only: the binary header is written with printf octal escapes.

root=${1:-.}
out=${2:-build/slopcraft.ico}
index="$root/assets/indexes/1.12.json"

[ -f "$index" ] || { echo "mkicon: $index not found" >&2; exit 1; }

# The index is JSON; each object is  "icons/icon_16x16.png": {"hash": "<40 hex>", "size": N}
object() {
    h=$(tr -d '\r\n' < "$index" | sed -n "s|.*\"icons/$1\"[^}]*\"hash\"[^\"]*\"\([0-9a-f]\{40\}\)\".*|\1|p")
    [ -n "$h" ] || return 1
    f="$root/assets/objects/$(printf %s "$h" | cut -c1-2)/$h"
    [ -f "$f" ] || return 1
    printf %s "$f"
}

png16=$(object icon_16x16.png) || { echo "mkicon: icons/icon_16x16.png is not in the asset index or objects" >&2; exit 1; }
png32=$(object icon_32x32.png) || { echo "mkicon: icons/icon_32x32.png is not in the asset index or objects" >&2; exit 1; }

size16=$(wc -c < "$png16" | tr -d ' ')
size32=$(wc -c < "$png32" | tr -d ' ')

byte() { printf "\\$(printf %o "$1")"; }
le16() { byte $(($1 & 255)); byte $((($1 >> 8) & 255)); }
le32() { le16 $(($1 & 65535)); le16 $((($1 >> 16) & 65535)); }

# ICONDIRENTRY: width, height, colour count, reserved, planes, bits per pixel, image size, image offset
entry() {
    byte "$1"; byte "$1"; byte 0; byte 0
    le16 1; le16 32
    le32 "$2"; le32 "$3"
}

mkdir -p "$(dirname "$out")" || exit 1
tmp="$out.tmp"
{
    le16 0; le16 1; le16 2                       # ICONDIR: reserved, type 1 (icon), two images
    entry 16 "$size16" 38                        # 6 + 2 * 16 bytes of directory come first
    entry 32 "$size32" $((38 + size16))
    cat "$png16" "$png32"
} > "$tmp" && mv "$tmp" "$out" || { rm -f "$tmp"; exit 1; }

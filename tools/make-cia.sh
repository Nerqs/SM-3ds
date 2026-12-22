#!/bin/sh
# Packs a built .elf into a .cia with the committed Linux tools (tools/bin: bannertool, makerom), the HOME Menu assets
# in resources/ and the romfs. For Windows, where devkitPro has no bannertool: run it through WSL (build-all.ps1 does).
# Linux and CI can use the Makefile's `cia` target instead.
#   tools/make-cia.sh ELF OUT.cia "TITLE" PRODUCT_CODE UNIQUE_ID VERSION ["AUTHOR"]
#   e.g. tools/make-cia.sh output/SuperMetroid3DSNew.elf output/x.cia "Super Metroid 3DS New" SM3DS-NEW 0xF53D1 v1.0.16
set -e
[ $# -ge 6 ] || { sed -n '2,7p' "$0"; exit 2; }
elf=$1 out=$2 title=$3 code=$4 uid=$5 version=$6 author=${7:-Nerqs, snesrev, C. Averill, tinaut1986}
root=$(cd "$(dirname "$0")/.." && pwd)
bin=$root/tools/bin
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
chmod +x "$bin/bannertool" "$bin/makerom" 2>/dev/null || cp "$bin/bannertool" "$bin/makerom" "$tmp/"
[ -x "$bin/makerom" ] || bin=$tmp; chmod +x "$tmp"/* 2>/dev/null || true
set -- $(echo "$version" | sed -nE 's/^v?([0-9]+)\.([0-9]+)\.([0-9]+).*/\1 \2 \3/p')
major=${1:-0} minor=${2:-0} micro=${3:-0}
audio=$root/resources/audio/audio
if [ -f "$audio.cwav" ]; then audio_arg="-ca $audio.cwav"; else audio_arg="-a $audio.wav"; fi
"$bin/bannertool" makebanner -i "$root/resources/banner.png" $audio_arg -o "$tmp/banner.bnr" > /dev/null
long=$(printf '%s %s' "$title" "$version" | cut -c1-64)
"$bin/bannertool" makesmdh -s "$title" -l "$long" -p "$author" -i "$root/resources/icon.png" -o "$tmp/icon.icn" > /dev/null
# bannertool keeps 32 characters of the publisher (the SMDH has room for 64): with the .smdh smdhtool made for the
# 3dsx beside the elf, its 16 language copies replace bannertool's.
smdh=${elf%.elf}.smdh
if [ -f "$smdh" ]; then
  for i in 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
    dd if="$smdh" of="$tmp/icon.icn" bs=1 count=128 skip=$((392 + i * 512)) seek=$((392 + i * 512)) conv=notrunc 2>/dev/null
  done
fi
"$bin/makerom" -f cia -o "$out" -DAPP_ENCRYPTED=false -rsf "$root/resources/template.rsf" -target t -exefslogo \
  -elf "$elf" -icon "$tmp/icon.icn" -banner "$tmp/banner.bnr" -DAPP_TITLE="$title" -DAPP_PRODUCT_CODE="$code" \
  -DAPP_UNIQUE_ID="$uid" -DAPP_ROMFS="$root/romfs" -DAPP_SYSTEM_MODE="64MB" -DAPP_SYSTEM_MODE_EXT="Legacy" \
  -major "$major" -minor "$minor" -micro "$micro"
echo "built $out ($title, $code, $uid, $major.$minor.$micro)"

#!/bin/sh
# usage: build.sh official/FLASH0.ARK output/FLASH0.ARK
# Needs Docker. The first file is the one in ARK_01234 of ARK-4 v42069r206.
set -eu
[ $# -eq 2 ] || { sed -n '2,3s/^# //p' "$0"; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
commit=7c03c3735503dc3fad999f4687b890fefef6467d
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

git init -q "$work/ark"
git -C "$work/ark" fetch -q --depth 1 https://github.com/PSP-Archive/ARK-4 $commit
git -C "$work/ark" checkout -q FETCH_HEAD
docker build -q --platform linux/amd64 -t ark4-sdk -f "$here/Dockerfile" "$work/ark"

git -C "$work/ark" apply "$here/ark4-wifi.patch"
docker run --rm --network none --platform linux/amd64 -v "$work/ark:/ark" ark4-sdk sh -ec '
    for lib in SystemCtrlForKernel ansi-c graphics; do make -C libs/$lib; cp libs/$lib/*.a libs/; done
    make -C core/compat/psp/rebootex
    make -C core/compat/psp
    mkdir -p dist
    make -f common/make/mod_enc.mak dist/PSPCOMP.BIN Q= PYTHON=python3
' > "$work/log" 2>&1 || { tail -20 "$work/log"; exit 1; }
python3 "$here/repack.py" "$1" "$work/ark/dist/PSPCOMP.BIN" "$2"

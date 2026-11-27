#!/usr/bin/env bash
# Build the patched 32-bit dxgi.dll (DXGI desktop duplication from cs-capture) for the
# installed Wine version: fetch the matching source, apply wine-dxgi-duplication.patch,
# build only dlls/dxgi, and drop Wine's "builtin" marker so Wine loads it from the
# app directory instead of substituting its own copy.
#
# Requires: git, mingw-w64-gcc, and Wine's build dependencies.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
TAG="wine-$(wine --version | sed 's/^wine-//; s/ .*//')"
SRC="$HERE/wine-src"
BUILD="$HERE/wine-build"

if [ ! -d "$SRC" ]; then
    git clone --depth 1 --branch "$TAG" https://gitlab.winehq.org/wine/wine.git "$SRC"
    git -C "$SRC" apply "$HERE/wine-dxgi-duplication.patch"
elif [ "$(git -C "$SRC" describe --tags)" != "$TAG" ]; then
    echo "$SRC is $(git -C "$SRC" describe --tags) but Wine is $TAG; remove it to rebuild." >&2
    exit 1
fi

# Keep the shared-memory layout in sync with the capture helper.
{ echo "/* Copy of capture/csfb.h in this repo; keep in sync. */"; cat "$HERE/capture/csfb.h"; } \
    > "$SRC/dlls/dxgi/csfb.h"

mkdir -p "$BUILD"
[ -f "$BUILD/Makefile" ] || (cd "$BUILD" && "$SRC/configure" --enable-archs=i386,x86_64 --disable-tests)
make -C "$BUILD" -j"$(nproc)" dlls/dxgi/i386-windows/dxgi.dll

python3 - "$BUILD/dlls/dxgi/i386-windows/dxgi.dll" "$HERE/dxgi.dll" <<'PY'
import sys
b = bytearray(open(sys.argv[1], "rb").read())
marker = b"Wine builtin DLL"
i = b.find(marker)
assert 0 < i < 0x100, "builtin marker not found"
b[i:i + len(marker)] = b"Wine patched DLL"
open(sys.argv[2], "wb").write(b)
PY
echo "Built $HERE/dxgi.dll for $TAG"

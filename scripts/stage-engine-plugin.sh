#!/usr/bin/env bash
# Builds the runtime as a shared C library and copies the engine plugin, with
# that library, into a project: <project>/Plugins/OgcCdbTerrain.
#
#   scripts/stage-engine-plugin.sh <project folder>
#
# The project folder is the one with the .uproject file. ogccdb-core is taken
# from a clone next to this one (cloned if missing) and built with
# position-independent code, as the shared library needs, into $OGCCDB_PREFIX
# (default ~/ogccdb-prefix). Run again after pulling changes.
set -euo pipefail

if [ $# -ne 1 ]; then
    echo "usage: $0 <project folder>" >&2
    exit 2
fi
PROJECT=$(cd "$1" && pwd)
if ! ls "$PROJECT"/*.uproject >/dev/null 2>&1; then
    echo "error: no .uproject file in $PROJECT" >&2
    exit 1
fi

HERE=$(cd "$(dirname "$0")/.." && pwd)
PARENT=$(dirname "$HERE")
PREFIX=${OGCCDB_PREFIX:-$HOME/ogccdb-prefix}
BUILD_DIR=build-shared

if [ ! -d "$PARENT/ogccdb-core" ]; then
    # gh handles private repositories when it is signed in; plain git otherwise.
    if ! { command -v gh >/dev/null 2>&1 && gh repo clone fyrdm/ogccdb-core "$PARENT/ogccdb-core"; }; then
        rm -rf "${PARENT:?}/ogccdb-core"
        git clone https://github.com/fyrdm/ogccdb-core.git "$PARENT/ogccdb-core"
    fi
fi

echo "== ogccdb-core (position-independent)"
cmake -S "$PARENT/ogccdb-core" -B "$PARENT/ogccdb-core/$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DOGCCDB_BUILD_TESTS=OFF -DCMAKE_INSTALL_PREFIX="$PREFIX"
cmake --build "$PARENT/ogccdb-core/$BUILD_DIR"
cmake --install "$PARENT/ogccdb-core/$BUILD_DIR"

echo "== ogccdb-runtimepublisher (shared C library)"
cmake -S "$HERE" -B "$HERE/$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DOGCCDB_RUNTIME_BUILD_SHARED_C=ON -DOGCCDB_RUNTIME_BUILD_TESTS=OFF \
    -DCMAKE_PREFIX_PATH="$PREFIX" -DCMAKE_INSTALL_PREFIX="$PREFIX"
cmake --build "$HERE/$BUILD_DIR"
LIB="$HERE/$BUILD_DIR/libogccdb_runtime_c.so"
if ldd "$LIB" | grep -q "not found"; then
    echo "error: $LIB needs libraries that are not installed:" >&2
    ldd "$LIB" | grep "not found" >&2
    exit 1
fi

echo "== plugin -> $PROJECT/Plugins/OgcCdbTerrain"
DEST="$PROJECT/Plugins/OgcCdbTerrain"
THIRD="$DEST/Source/ThirdParty/OgcCdbRuntime"
mkdir -p "$DEST"
rm -rf "$DEST/Source"  # Binaries and Intermediate stay: the engine rebuilds what changed
cp -r "$HERE/plugins/OgcCdbTerrain/Source" "$HERE/plugins/OgcCdbTerrain/OgcCdbTerrain.uplugin" \
    "$HERE/plugins/OgcCdbTerrain/README.md" "$DEST/"
mkdir -p "$THIRD/include/ogccdb/runtime" "$THIRD/lib"
cp "$HERE/include/ogccdb/runtime/ogccdb_runtime.h" "$THIRD/include/ogccdb/runtime/"
cp "$LIB" "$THIRD/lib/"

echo
echo "Done. The plugin is in $DEST."
echo "Next: build the project's editor target (or open the project and let it build),"
echo "then place a 'CDB Terrain' actor and set its CDB Path. See $DEST/README.md."

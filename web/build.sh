#!/usr/bin/env bash
# Builds the WebAssembly module for the demo page (docs/ome.js, docs/ome.wasm).
# Requires Emscripten (emcc).
#
#   bash web/build.sh
#   python3 -m http.server 8000 --directory docs    # then open http://localhost:8000

set -euo pipefail
cd "$(dirname "$0")/.."

if ! command -v emcc >/dev/null 2>&1; then
    echo "emcc not found; install Emscripten first" >&2
    exit 1
fi

echo "Compiling with $(emcc --version | head -n 1)"

emcc -std=c++17 -O2 -DNDEBUG \
    -Iinclude -Ibench -Iweb \
    src/order_book.cpp \
    src/replay.cpp \
    bench/workload.cpp \
    web/flow_simulator.cpp \
    web/ome_web.cpp \
    --no-entry \
    -sMODULARIZE=1 \
    -sEXPORT_NAME=createOme \
    -sALLOW_MEMORY_GROWTH=1 \
    -sENVIRONMENT=web \
    -o docs/ome.js

echo "Built:"
ls -l docs/ome.js docs/ome.wasm

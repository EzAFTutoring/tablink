#!/bin/sh
# Cross-compiles tablink.exe for Windows on ARM64 (and x64) using Zig's clang + mingw-w64.
set -e
cd "$(dirname "$0")/.."
python3 - <<'EOF'
html = open('web/index.html', encoding='utf-8').read()
assert ')TABLINK"' not in html
open('host/page.h', 'w', encoding='utf-8').write(
    '// Generated from web/index.html by tools/build.sh\n#pragma once\n'
    'static const char* TABLINK_PAGE = R"TABLINK(' + html + ')TABLINK";\n')
EOF
mkdir -p dist
for arch in aarch64 x86_64; do
  python3 -m ziglang c++ -target $arch-windows-gnu -std=c++20 -O2 -Wall -Wno-unused-function \
    -Wno-missing-field-initializers -DUNICODE -D_UNICODE \
    host/main.cpp host/server.cpp host/capture.cpp host/encoder.cpp host/input.cpp \
    -o dist/tablink-$arch.exe \
    -lws2_32 -ld3d11 -ldxgi -lmfplat -lmfuuid -lmf -lole32 -loleaut32 -luser32 -lstrmiids -lwmcodecdspuuid \
    -static
done
rm -f dist/*.pdb
ls -la dist

$ErrorActionPreference = "Stop"

Write-Host "Building nsc.exe..."
g++ -std=c++23 -O2 -Wall -Wextra -Isrc `
    src/main.cpp `
    src/frontend/lexer.cpp `
    src/frontend/parser.cpp `
    src/frontend/sema.cpp `
    src/middle/opt.cpp `
    src/middle/nir.cpp `
    src/backend/emit_c.cpp `
    src/backend/emit_cpp.cpp `
    src/backend/emit_js.cpp `
    src/backend/emit_py.cpp `
    src/backend/emit_wasm.cpp `
    src/backend/emit_native.cpp `
    src/tools/fmt.cpp `
    src/tools/interp.cpp `
    src/tools/lsp.cpp `
    -o nsc.exe

if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "Built nsc.exe successfully."

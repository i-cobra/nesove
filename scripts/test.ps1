$ErrorActionPreference = "Stop"

if (-not (Test-Path .\nsc.exe)) {
    & .\scripts\build.ps1
}

New-Item -ItemType Directory -Force -Path build_test | Out-Null

try {
    foreach ($name in @("hello", "control_flow", "square", "product", "python_demo", "arrays_loops", "stdlib_demo", "oop_demo")) {
        $file = "examples\$name.ns"
        Write-Host "=== Testing $name ==="

        $outRun = (& .\nsc.exe run $file) -join "`n"

        .\nsc.exe $file --emit=c -O3 -o "build_test\$name.c"
        gcc -O2 "build_test\$name.c" -o "build_test\${name}_c.exe"
        $outC = (& ".\build_test\${name}_c.exe") -join "`n"

        .\nsc.exe $file --emit=cpp -O3 -o "build_test\$name.cpp"
        g++ -std=c++23 -O2 "build_test\$name.cpp" -o "build_test\${name}_cpp.exe"
        $outCpp = (& ".\build_test\${name}_cpp.exe") -join "`n"

        .\nsc.exe $file --emit=es2015 -O3 -o "build_test\${name}_es2015.js"
        $outJs15 = (& node "build_test\${name}_es2015.js") -join "`n"

        .\nsc.exe $file --emit=es2025 -O3 -o "build_test\${name}_es2025.js"
        $outJs25 = (& node "build_test\${name}_es2025.js") -join "`n"

        .\nsc.exe $file --emit=py -O3 -o "build_test\$name.py"
        $outPy = (& python "build_test\$name.py") -join "`n"

        .\nsc.exe $file --emit=native -O3 -o "build_test\${name}_native.exe"
        $outNative = (& ".\build_test\${name}_native.exe") -join "`n"

        if ($outC -ne $outRun -or $outC -ne $outCpp -or $outC -ne $outJs15 -or $outC -ne $outJs25 -or $outC -ne $outPy -or $outC -ne $outNative) {
            throw "Output mismatch for $name (Run='$outRun', C='$outC', Native='$outNative')"
        }
        Write-Host "  PASS (Run, C, C++, ES2015, ES2025, Py, Native): $outC"
    }

    Write-Host "=== Testing memory (Run, C, C++, Native) ==="
    $mRun = (& .\nsc.exe run examples\memory.ns) -join "`n"
    .\nsc.exe examples\memory.ns --emit=c -o build_test\memory.c
    gcc -O2 build_test\memory.c -o build_test\memory_c.exe
    $mC = (& .\build_test\memory_c.exe) -join "`n"
    .\nsc.exe examples\memory.ns --emit=native -o build_test\memory_native.exe
    $mN = (& .\build_test\memory_native.exe) -join "`n"
    if ($mC -ne $mN -or $mC -ne $mRun) { throw "Output mismatch for memory" }
    Write-Host "  PASS: $mN"

    Write-Host "=== Testing WebAssembly (.wasm) ==="
    .\nsc.exe examples\hello.ns --emit=wasm -o build_test\hello.wasm
    $wOut = node -e "const fs=require('fs'); WebAssembly.instantiate(fs.readFileSync('build_test/hello.wasm'),{env:{print_i32:console.log,print_f64:console.log}}).then(r=>r.instance.exports.entry())"
    if ($wOut -ne "30") { throw "Wasm test failed: $wOut" }
    .\nsc.exe tests\test_std_math.ns --emit=wasm -o build_test\test_std_math.wasm
    node -e "const fs=require('fs'); WebAssembly.instantiate(fs.readFileSync('build_test/test_std_math.wasm'),{env:{print_i32:console.log,print_f64:console.log}}).then(r=>{const e=r.instance.exports; e.test_iabs_and_minmax(); e.test_ipow_gcd_lcm(); e.test_parity_and_fib(); if(e.fib(10)!==55) process.exit(1);})"
    if ($LASTEXITCODE -ne 0) { throw "Wasm std_math unit tests failed" }
    Write-Host "  PASS: $wOut + test_std_math.wasm (all assertions passed)"

    Write-Host "=== Testing Linux ELF64 & Typed NIR & Formatter ==="
    .\nsc.exe examples\hello.ns --emit=native --target=x86_64-linux -o build_test\hello_linux
    python -c "import pathlib; b=pathlib.Path('build_test/hello_linux').read_bytes(); assert b[:4]==b'\x7fELF' and b[4]==2 and b[18]==62"
    .\nsc.exe examples\control_flow.ns --emit=nir -O3 -o build_test\control_flow.nir
    $fmtOut = .\nsc.exe fmt examples\hello.ns
    if (-not ($fmtOut -match "func add")) { throw "Formatter test failed" }
    Write-Host "  PASS: ELF64, NIR, nsc fmt"

    Write-Host "=== Testing nsc test & nsc check (negative diagnostics) ==="
    .\nsc.exe test tests
    if ($LASTEXITCODE -ne 0) { throw "nsc test failed" }
    .\nsc.exe check examples\stdlib_demo.ns | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "nsc check failed on valid file" }
    $badCases = @(
        "entry { x := 1`n x = 2 }",
        "entry { break }",
        "entry { var x: int32 = 1`n p := ref x`n write(p, 2) }",
        "entry { if 123 { print(1) } }"
    )
    for ($i = 0; $i -lt $badCases.Length; $i++) {
        $badFile = "build_test\bad_$i.ns"
        [System.IO.File]::WriteAllText((Join-Path (Get-Location) $badFile), $badCases[$i], [System.Text.UTF8Encoding]::new($false))
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        $null = .\nsc.exe check $badFile 2>&1
        $exitCode = $LASTEXITCODE
        $ErrorActionPreference = $prevEap
        if ($exitCode -eq 0) { throw "Expected nsc check to reject bad case $i" }
    }
    Write-Host "  PASS: nsc test + 4 negative diagnostic checks"

    Write-Host "=== Testing Native assert / assert_eq ==="
    $okSrc = "entry { assert(2 + 2 == 4)`n assert_eq(6 * 7, 42)`n print(`"ok`") }"
    [System.IO.File]::WriteAllText((Join-Path (Get-Location) "build_test\assert_ok.ns"), $okSrc, [System.Text.UTF8Encoding]::new($false))
    .\nsc.exe build_test\assert_ok.ns --emit=native -o build_test\assert_ok.exe
    $aOk = (& .\build_test\assert_ok.exe) -join "`n"
    if ($LASTEXITCODE -ne 0 -or $aOk -ne "ok") { throw "Native assert_ok failed" }

    $failSrc = "entry { assert_eq(1, 2) }"
    [System.IO.File]::WriteAllText((Join-Path (Get-Location) "build_test\assert_fail.ns"), $failSrc, [System.Text.UTF8Encoding]::new($false))
    .\nsc.exe build_test\assert_fail.ns --emit=native -o build_test\assert_fail.exe
    $prevEap2 = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & .\build_test\assert_fail.exe
    $failCode = $LASTEXITCODE
    $ErrorActionPreference = $prevEap2
    if ($failCode -ne 1) { throw "Expected native assert_fail exit code 1, got $failCode" }
    Write-Host "  PASS: Native assert_ok (exit 0) & assert_fail (exit 1)"

    Write-Host "=== Testing Windows App Dev Library (std.win32) ==="
    .\nsc.exe examples\win32_sysinfo.ns --emit=native -o build_test\win32_sysinfo.exe
    $w32Out = (& .\build_test\win32_sysinfo.exe) -join "`n"
    if ($LASTEXITCODE -ne 0 -or -not ($w32Out -match "Win32 SDK OK")) { throw "Win32 sysinfo test failed: $w32Out" }
    .\nsc.exe examples\win32_gui_demo.ns --emit=native -o build_test\win32_gui_demo.exe
    if ($LASTEXITCODE -ne 0) { throw "Win32 GUI demo build failed" }
    .\nsc.exe examples\win32_paint_demo.ns --emit=native -o build_test\win32_paint_demo.exe
    if ($LASTEXITCODE -ne 0) { throw "Win32 Paint demo build failed" }
    .\nsc.exe examples\win32_modern_app\main.ns --emit=native -o build_test\win32_modern_app.exe
    if ($LASTEXITCODE -ne 0) { throw "Win32 Modern App build failed" }
    .\nsc.exe examples\file_io_demo.ns --emit=native -o build_test\file_io_demo.exe
    $ioOut = (& .\build_test\file_io_demo.exe) -join "`n"
    if ($LASTEXITCODE -ne 0 -or -not ($ioOut -match "std.io OK")) { throw "std.io test failed: $ioOut" }
    .\nsc.exe examples\net_demo.ns --emit=native -o build_test\net_demo.exe
    $netOut = (& .\build_test\net_demo.exe) -join "`n"
    if ($LASTEXITCODE -ne 0 -or -not ($netOut -match "std.net OK")) { throw "std.net test failed: $netOut" }
    Write-Host "  PASS: std.win32 + std.io + std.net (native PE64)"

    Write-Host "=== Testing Language Server (nsc lsp) ==="
    @'
import subprocess, json
def frame(obj):
    b = json.dumps(obj).encode('utf-8')
    return f'Content-Length: {len(b)}\r\n\r\n'.encode('ascii') + b
good_src = 'func add(int32 a, int32 b): int32 {\n    return a + b\n}\nentry {\n    print(add(1, 2))\n}\n'
payload = (
    frame({'jsonrpc':'2.0','id':1,'method':'initialize','params':{}}) +
    frame({'jsonrpc':'2.0','method':'textDocument/didOpen','params':{'textDocument':{'uri':'file:///bad.ns','text':'entry { x := 1\nx = 2 }'}}}) +
    frame({'jsonrpc':'2.0','method':'textDocument/didOpen','params':{'textDocument':{'uri':'file:///good.ns','text':good_src}}}) +
    frame({'jsonrpc':'2.0','id':2,'method':'textDocument/documentSymbol','params':{'textDocument':{'uri':'file:///good.ns'}}}) +
    frame({'jsonrpc':'2.0','id':3,'method':'textDocument/hover','params':{'textDocument':{'uri':'file:///good.ns'},'position':{'line':4,'character':11}}}) +
    frame({'jsonrpc':'2.0','id':4,'method':'shutdown'}) +
    frame({'jsonrpc':'2.0','method':'exit'})
)
p = subprocess.run(['./nsc.exe', 'lsp'], input=payload, capture_output=True, check=True)
out = p.stdout.decode('utf-8')
assert 'nsc-lsp' in out and 'publishDiagnostics' in out and 'immutable' in out, out
assert 'func add(int32 a, int32 b): int32' in out, out
assert '"name":"add"' in out and '"name":"entry"' in out, out
print('  PASS: nsc lsp (initialize + diagnostics + symbols + hover + shutdown)')
'@ | python -
    if ($LASTEXITCODE -ne 0) { throw "LSP test failed" }

    Write-Host "All tests passed!"
} finally {
    Remove-Item -Recurse -Force build_test -ErrorAction SilentlyContinue
}
exit 0

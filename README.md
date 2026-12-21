# Nesove

> **Write once. Generate anywhere. Run native.**

Nesove is a statically typed systems programming language with an independent native x86-64 machine-code backend (emitting **Windows PE64 `.exe`**, **Linux ELF64**, **WebAssembly `.wasm`**, and raw `--emit=bin` without an external assembler or linker) and first-class source generation for **C**, **C++**, **JavaScript (ES2015–ES2025)**, and **Python 3**.

- **Source extension:** `.ns`
- **Compiler:** `nsc` (implemented in C++23)
- **Specification:** `docs/Nesove_Language_Specification.docx`

---

## Features

- **Independent native codegen:** Encodes x86-64 instructions directly to Windows PE64 `.exe` (with multi-DLL import tables, SSE2 floats, callee-saved register allocation, and leaf-function fast paths like `89 C8 01 D0 C3`), static Linux ELF64 (`--target=x86_64-linux`), and raw machine bytes (`--emit=bin`).
- **WebAssembly binary output:** Emits standalone `.wasm` binary modules (`--emit=wasm`) with no external toolchain.
- **Multi-target source exports:** Generates readable, standalone **C11** (`--emit=c`), **C++23** (`--emit=cpp`), **JavaScript ES2015–ES2025** (`--emit=js`, `--emit=es2015`..`es2025`), and **Python 3** (`--emit=py`).
- **Typed NIR & optimizer:** Lowers to Typed Intermediate Representation (`--emit=nir`) and performs constant folding, dead-code elimination, and branch simplification at `-O1`..`-O3`.
- **Systems & portable features:** Fixed-width integers (`int8`–`int64`, `uint8`–`uint64`), `float32`/`float64`, `bool`, `string`, `data` records, arrays (`[e1, e2]`, `arr[i]`, `len(arr)`), `repeat ... as`, `while`, `break`/`continue`, `{expr}` interpolation, multi-file `use` modules (including `std.math` and `std.algo`), `ref` pointers, `memory { alloc / read / write / free }`, `extern func` C ABI FFI, an in-process interpreter (`nsc run` / `nsc repl`), and a built-in formatter (`nsc fmt`).

---

## Building & Testing

Requires a C++23 compiler (tested with MinGW `g++` 16.1.0 on Windows x86-64):

```powershell
# Build nsc.exe
.\scripts\build.ps1

# Run the full test suite (C, C++, ES2015, ES2025, Python, Native PE64, Wasm, ELF64, NIR, fmt)
.\scripts\test.ps1
```

---

## Usage

```powershell
# Standalone Windows x86-64 PE64 executable
.\nsc.exe examples\product.ns --emit=native -O3 -o product.exe
.\product.exe

# Standalone static Linux x86-64 ELF64 binary
.\nsc.exe examples\hello.ns --emit=native --target=x86_64-linux -o hello_linux

# Standalone WebAssembly binary (.wasm)
.\nsc.exe examples\hello.ns --emit=wasm -o hello.wasm

# Source exports: C, C++, JavaScript (ES2015..ES2025), Python 3
.\nsc.exe examples\product.ns --emit=c -o product.c
.\nsc.exe examples\product.ns --emit=cpp -o product.cpp
.\nsc.exe examples\product.ns --emit=es2015 -o product_es2015.js
.\nsc.exe examples\product.ns --emit=es2025 -o product_es2025.js
.\nsc.exe examples\product.ns --emit=py -o product.py

# Inspect Typed NIR or raw x86-64 machine bytes
.\nsc.exe examples\control_flow.ns --emit=nir -O3 -o control_flow.nir
.\nsc.exe examples\hello.ns --emit=bin -o hello.bin

# Run immediately with the built-in interpreter, type-check, test, or launch the REPL
.\nsc.exe run examples\stdlib_demo.ns
.\nsc.exe check examples\stdlib_demo.ns
.\nsc.exe test tests
.\nsc.exe repl

# Format a Nesove source file (add -w to write in place)
.\nsc.exe fmt examples\hello.ns
```

---

## Examples

| File | Demonstrates |
| --- | --- |
| `examples/hello.ns` | Functions, `:=` inference, `entry`, `print` |
| `examples/control_flow.ns` | `val`, `var`, `repeat N as i`, `if`/`else` |
| `examples/product.ns` | `data` records, `portable func`, floats, `{expr}` string interpolation |
| `examples/square.ns` | `uint32` wrapping multiplication across all targets |
| `examples/memory.ns` | `ref` pointers and `memory { write(...) }` blocks |
| `examples/python_demo.ns` | Records (`@dataclass`), portable functions, loops, interpolation |
| `examples/arrays_loops.ns` | Arrays, indexing, `len()`, `break`/`continue`, mutable record fields |
| `examples/oop_demo.ns` | OOP: `class`, methods with `self`, single inheritance (`class Child : Parent`), method overriding |
| `examples/stdlib_demo.ns` | Standard library imports (`use std.math`, `use std.algo`) |
| `examples/file_io_demo.ns` | Standard File I/O library (`use std.io`: write, append, read, copy, move, delete) |
| `examples/net_demo.ns` | Standard Networking & HTTP library (`use std.net`: Winsock2 TCP/UDP + WININET HTTP) |
| `examples/win32_sysinfo.ns` | Windows App Dev library (`std.win32.app`: screen metrics, PID, uptime, HWND) |
| `examples/win32_gui_demo.ns` | Native Windows GUI app (`msg_confirm`, `app_create_window`, `app_info`) |
| `examples/win32_paint_demo.ns` | Native Win32 UI widgets + 2D GDI32 graphics (`gdi_fill_rect`, `gdi_draw_circle`, `gdi_draw_line`, `gdi_draw_text`) |

---

## Directory Structure

```text
nesove/
├── .github/workflows/    # CI & cross-platform GitHub Release workflows
├── docs/                 # Language specification (Nesove_Language_Specification.docx)
├── examples/             # Example .ns programs
├── scripts/              # build.ps1 and test.ps1
├── std/                  # Built-in standard library (math.ns, algo.ns, win32/{kernel32,user32,gdi32,shell32,fs,io,audio,registry,dialog,ui,app}.ns)
└── src/
    ├── main.cpp          # CLI driver (nsc)
    ├── frontend/         # token.hpp, ast.hpp, lexer, parser, sema
    ├── middle/           # opt (constant folding/DCE), nir (Typed IR)
    ├── backend/          # emit_c, emit_cpp, emit_js, emit_py, emit_wasm, emit_native (PE64/ELF64/bin)
    └── tools/            # fmt (formatter), interp (nsc run / repl / test), lsp (Language Server)
```

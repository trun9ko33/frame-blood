# Windows Native D3D12 + DirectComposition Shim

This directory isolates the Windows-only `extern service WinD3D12` binding declaration
(`win_d3d12_ffi.blood`) from the pure-Blood `pkg/render/*.blood` batch so Linux
`blood check`, `blood lint`, and `blood test` run with zero Windows dependencies.

## Cross-Compiling `pkg/render/c/d3d12_renderer.c`

`windows/cross-build.sh` compiles the C23 shim to COFF `.obj` against `xwin`:

```sh
clang -c -std=c23 -O3 -march=x86-64-v3 -fms-runtime-lib=dll \
  --target=x86_64-pc-windows-msvc \
  -isystem "$XWIN/crt/include" \
  -isystem "$XWIN/sdk/include/ucrt" \
  -isystem "$XWIN/sdk/include/um" \
  -isystem "$XWIN/sdk/include/shared" \
  -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -DCOBJMACROS \
  -Wall -Wextra \
  pkg/render/c/d3d12_renderer.c -o build/win/d3d12_renderer.obj
```

Link `d3d12_renderer.obj` with `d3d12.lib dxgi.lib dxguid.lib` (zero static link to
`d3dcompiler_47.dll`, `dxcompiler.dll`, or `dcomp.dll` — all three are loaded lazily
via `LoadLibraryW` / `GetProcAddress`).

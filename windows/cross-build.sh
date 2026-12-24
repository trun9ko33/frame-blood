#!/usr/bin/env bash
# Cross-compile frame-blood Windows x64 PE32+ binaries from Linux using:
#   blood --emit=ir --target x86_64-pc-windows-msvc
#   clang-18 (-O3, -flto=thin optional, -march=x86-64-v3, C23 Win32 shims)
#   lld-link-18 + xwin Windows 11 SDK (10.0.26100)
#
# Outputs (no intermediate .obj files left in dist/):
#   dist/windows-x64/frame-blood-tools.exe   (SUBSYSTEM:CONSOLE, 0 GUI/media shims)
#   dist/windows-x64/frame-blood-worker.exe  (SUBSYSTEM:WINDOWS, 5 C23 shims / 100 fb_* symbols)
#   dist/windows-x64/frame-blood-ui.exe      (SUBSYSTEM:WINDOWS, 3 C23 shims / 56 fb_* symbols)
#   dist/windows-x64/SHA256SUMS.txt
#   dist/windows-x64/BUILD_MANIFEST.txt

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/dist/windows-x64}"
WORK_DIR="${WORK_DIR:-/tmp/frame-blood-win-cross}"
XWIN="${XWIN:-/home/antigravity/re-workspace/xwin}"
BLOOD="${BLOOD:-/home/antigravity/.blood/bin/blood}"
CLANG="${CLANG:-clang-18}"
LLD_LINK="${LLD_LINK:-lld-link-18}"
OBJDUMP="${OBJDUMP:-llvm-objdump-18}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
USE_LTO=1
KEEP_WORK=0
TARGETS=("tools" "worker" "ui")

# Default Blood package entry symbols (can be overridden via env vars).
CLI_ENTRY="${CLI_ENTRY:-cli.main}"
WORKER_ENTRY="${WORKER_ENTRY:-worker.main}"
UI_ENTRY="${UI_ENTRY:-manager.main}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --no-lto) USE_LTO=0; shift ;;
        --lto) USE_LTO=1; shift ;;
        --jobs) JOBS="$2"; shift 2 ;;
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --work-dir) WORK_DIR="$2"; shift 2 ;;
        --xwin) XWIN="$2"; shift 2 ;;
        --keep-work) KEEP_WORK=1; shift ;;
        --only) IFS=',' read -r -a TARGETS <<< "$2"; shift 2 ;;
        --cli-entry) CLI_ENTRY="$2"; shift 2 ;;
        --worker-entry) WORKER_ENTRY="$2"; shift 2 ;;
        --ui-entry) UI_ENTRY="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,15p' "$0"
            exit 0
            ;;
        *)
            echo "error: unknown option: $1" >&2
            exit 1
            ;;
    esac
done

for tool in "$BLOOD" "$CLANG" "$LLD_LINK"; do
    if ! command -v "$tool" >/dev/null 2>&1 && [[ ! -x "$tool" ]]; then
        echo "error: required tool not found: $tool" >&2
        exit 1
    fi
done

if [[ ! -d "$XWIN/crt/lib/x86_64" || ! -d "$XWIN/sdk/lib/um/x86_64" || ! -d "$XWIN/sdk/lib/ucrt/x86_64" ]]; then
    echo "error: xwin SDK not found at $XWIN" >&2
    exit 1
fi

mkdir -p "$OUT_DIR" "$WORK_DIR/shims"

LTO_CFLAGS=()
LTO_LDFLAGS=()
if [[ "$USE_LTO" -eq 1 ]]; then
    LTO_CFLAGS=("-flto=thin")
    LTO_LDFLAGS=("/OPT:LLDLTOJOBS=$JOBS")
fi

# Note: do NOT pass -DUNICODE here for IR shards (IR already uses exact symbols).
IR_CFLAGS=(
    -c -O3 -march=x86-64-v3 -ffp-contract=off
    -Wno-override-module -ffunction-sections -fdata-sections -faddrsig
    -Werror=frame-larger-than -fms-runtime-lib=dll
    -ffile-compilation-dir=. -fdebug-compilation-dir=.
    --target=x86_64-pc-windows-msvc
    "${LTO_CFLAGS[@]}"
)

C23_CFLAGS=(
    -c -std=c23 -O3 -march=x86-64-v3
    -ffunction-sections -fdata-sections -fms-runtime-lib=dll
    --target=x86_64-pc-windows-msvc
    -Wall -Wextra -Werror
    -isystem "$XWIN/crt/include"
    -isystem "$XWIN/sdk/include/ucrt"
    -isystem "$XWIN/sdk/include/um"
    -isystem "$XWIN/sdk/include/shared"
    -I"$REPO_ROOT/pkg/render/c"
    -I"$REPO_ROOT/pkg/audio/c"
    -I"$REPO_ROOT/pkg/video/c"
    -I"$REPO_ROOT/pkg/web/c"
    -I"$REPO_ROOT/pkg/desktop/c"
    -I"$REPO_ROOT/pkg/ui/c"
    -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -DCOBJMACROS
    "${LTO_CFLAGS[@]}"
)

CPP20_CFLAGS=(
    -c -std=c++20 -fno-exceptions -fno-rtti -O3 -march=x86-64-v3
    -ffunction-sections -fdata-sections -fms-runtime-lib=dll
    --target=x86_64-pc-windows-msvc
    -Wall -Wextra -Werror
    -isystem "$XWIN/crt/include"
    -isystem "$XWIN/sdk/include/ucrt"
    -isystem "$XWIN/sdk/include/um"
    -isystem "$XWIN/sdk/include/shared"
    -I"$SCRIPT_DIR"
    -I"$REPO_ROOT/pkg/render/c"
    -I"$REPO_ROOT/pkg/audio/c"
    -I"$REPO_ROOT/pkg/video/c"
    -I"$REPO_ROOT/pkg/web/c"
    -I"$REPO_ROOT/pkg/desktop/c"
    -I"$REPO_ROOT/pkg/ui/c"
    -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE
    "${LTO_CFLAGS[@]}"
)

compile_c_shim() {
    local src="$1"
    local obj="$2"
    shift 2
    echo "  [C23] $(basename "$src") -> $(basename "$obj")"
    "$CLANG" "${C23_CFLAGS[@]}" "$@" "$src" -o "$obj"
}

compile_cpp_shim() {
    local src="$1"
    local obj="$2"
    shift 2
    echo "  [C++20] $(basename "$src") -> $(basename "$obj")"
    "$CLANG" "${CPP20_CFLAGS[@]}" "$@" "$src" -o "$obj"
}

need_worker=0
need_ui=0
for t in "${TARGETS[@]}"; do
    [[ "$t" == "worker" ]] && need_worker=1
    [[ "$t" == "ui" ]] && need_ui=1
done

echo "==> Compiling Windows x64 C23/C++20 shims (xwin 10.0.26100, LTO=$USE_LTO, jobs=$JOBS)"
if [[ "$need_worker" -eq 1 || "$need_ui" -eq 1 ]]; then
    compile_c_shim "$REPO_ROOT/pkg/desktop/c/desktop_win.c" "$WORK_DIR/shims/desktop_win.obj"
fi
if [[ "$need_worker" -eq 1 ]]; then
    compile_c_shim "$REPO_ROOT/pkg/render/c/d3d12_renderer.c" "$WORK_DIR/shims/d3d12_renderer.obj"
    compile_c_shim "$REPO_ROOT/pkg/audio/c/wasapi_smtc.c" "$WORK_DIR/shims/wasapi_smtc.obj"
    compile_c_shim "$REPO_ROOT/pkg/video/c/video_win.c" "$WORK_DIR/shims/video_win.obj"
    compile_c_shim "$REPO_ROOT/pkg/web/c/webview2_win.c" "$WORK_DIR/shims/webview2_win.obj"
    compile_c_shim "$SCRIPT_DIR/fb_win_runtime.c" "$WORK_DIR/shims/fb_win_runtime_worker.obj" -DFB_ROLE_WORKER=1
    compile_cpp_shim "$SCRIPT_DIR/fb_worker_live.cpp" "$WORK_DIR/shims/fb_worker_live.obj"
    compile_cpp_shim "$SCRIPT_DIR/fb_win_entry.cpp" "$WORK_DIR/shims/fb_win_entry_worker.obj" -DFB_ROLE_WORKER=1
fi
if [[ "$need_ui" -eq 1 ]]; then
    compile_c_shim "$REPO_ROOT/pkg/ui/c/winhttp_win.c" "$WORK_DIR/shims/winhttp_win.obj"
    compile_c_shim "$REPO_ROOT/pkg/ui/c/ui_win_host.c" "$WORK_DIR/shims/ui_win_host.obj"
    compile_c_shim "$SCRIPT_DIR/fb_win_runtime.c" "$WORK_DIR/shims/fb_win_runtime_ui.obj" -DFB_ROLE_UI=1
    compile_cpp_shim "$SCRIPT_DIR/fb_ui_interactive.cpp" "$WORK_DIR/shims/fb_ui_interactive.obj"
    compile_cpp_shim "$SCRIPT_DIR/fb_win_entry.cpp" "$WORK_DIR/shims/fb_win_entry_ui.obj" -DFB_ROLE_UI=1
fi

build_target() {
    local role="$1"
    local entry="$2"
    local exe_name="$3"
    local subsystem="$4"
    shift 4
    local extra_objs=("$@")

    local ir_dir="$WORK_DIR/ir-$role"
    local obj_dir="$WORK_DIR/obj-$role"
    local out_exe="$OUT_DIR/$exe_name"
    rm -rf "$ir_dir" "$obj_dir"
    mkdir -p "$ir_dir" "$obj_dir"

    echo "==> [$role] Emitting Windows x64 LLVM IR for $entry"
    (
        cd "$REPO_ROOT"
        "$BLOOD" build "$entry" --emit=ir --target x86_64-pc-windows-msvc -o "$ir_dir"
    )

    mapfile -t ll_files < <(find "$ir_dir" -maxdepth 1 -name '*.ll' | sort)
    if [[ ${#ll_files[@]} -eq 0 ]]; then
        echo "error: no .ll shards emitted in $ir_dir" >&2
        exit 1
    fi

    echo "==> [$role] Compiling ${#ll_files[@]} IR shards (clang-18, -O3, -march=x86-64-v3, LTO=$USE_LTO)"
    printf '%s\0' "${ll_files[@]}" | xargs -0 -P "$JOBS" -I{} bash -c '
        ll="$1"; obj_dir="$2"; shift 2
        base="$(basename "$ll")"
        exec "$@" "$ll" -o "$obj_dir/$base.obj"
    ' _ {} "$obj_dir" "$CLANG" "${IR_CFLAGS[@]}"

    local objs=()
    while IFS= read -r -d '' o; do
        objs+=("$o")
    done < <(find "$obj_dir" -maxdepth 1 -name '*.obj' -print0 | sort -z)

    local res_args=()
    if [[ -f "$ir_dir/blood0.res" ]]; then
        res_args+=("$ir_dir/blood0.res")
    fi

    local entry_args=()
    local export_args=()
    local sys_libs=(
        kernel32.lib synchronization.lib bcrypt.lib ws2_32.lib
        legacy_stdio_definitions.lib msvcrt.lib ucrt.lib vcruntime.lib
    )

    if [[ "$subsystem" == "WINDOWS" ]]; then
        # fb_win_entry.cpp dispatches headless flags to Blood's `main(argc, argv, envp)`
        # and normal launches to the native interactive Direct2D UI / live desktop worker.
        entry_args+=("/ENTRY:wWinMainCRTStartup")
    fi

    if [[ "$role" == "worker" ]]; then
        export_args+=("/IMPLIB:$WORK_DIR/$role.lib" "/EXPORT:fb_win_runtime_info" "/EXPORT:fb_win_runtime_get_shims" "/EXPORT:fb_win_runtime_find_shim")
        sys_libs+=(
            user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib uuid.lib advapi32.lib
            d3d12.lib dxgi.lib dxguid.lib d2d1.lib windowscodecs.lib
            mf.lib mfplat.lib mfreadwrite.lib mfuuid.lib
        )
    elif [[ "$role" == "ui" ]]; then
        export_args+=("/IMPLIB:$WORK_DIR/$role.lib" "/EXPORT:fb_win_runtime_info" "/EXPORT:fb_win_runtime_get_shims" "/EXPORT:fb_win_runtime_find_shim")
        sys_libs+=(
            user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib uuid.lib advapi32.lib
            comdlg32.lib dwmapi.lib d3d12.lib dxgi.lib dxguid.lib
            d2d1.lib dwrite.lib windowscodecs.lib winhttp.lib
        )
    fi

    local rsp="$WORK_DIR/$role.rsp"
    {
        for o in "${objs[@]}"; do
            printf '"%s"\n' "$o"
        done
        for o in "${extra_objs[@]}"; do
            printf '"%s"\n' "$o"
        done
        for r in "${res_args[@]}"; do
            printf '"%s"\n' "$r"
        done
    } > "$rsp"

    echo "==> [$role] Linking $out_exe (/SUBSYSTEM:$subsystem)"
    "$LLD_LINK" \
        "/OUT:$out_exe" \
        /MACHINE:X64 \
        "/SUBSYSTEM:$subsystem" \
        "${entry_args[@]}" \
        "${export_args[@]}" \
        /Brepro \
        /NODEFAULTLIB:libcmt \
        /STACK:8388608 \
        /DYNAMICBASE \
        /HIGHENTROPYVA \
        /NXCOMPAT \
        /OPT:REF \
        /OPT:SAFEICF \
        "${LTO_LDFLAGS[@]}" \
        /DEBUG:NONE \
        /MANIFEST:NO \
        "/LIBPATH:$XWIN/crt/lib/x86_64" \
        "/LIBPATH:$XWIN/sdk/lib/ucrt/x86_64" \
        "/LIBPATH:$XWIN/sdk/lib/um/x86_64" \
        "@$rsp" \
        "${sys_libs[@]}"

    local sz
    sz="$(stat -c%s "$out_exe")"
    echo "    OK: $out_exe ($sz bytes, $(( (sz + 1023) / 1024 )) KiB)"
    if command -v "$OBJDUMP" >/dev/null 2>&1; then
        echo "    DLL imports:"
        "$OBJDUMP" -p "$out_exe" | grep 'DLL Name:' | sed 's/^/    /'
    fi
}

for t in "${TARGETS[@]}"; do
    case "$t" in
        tools)
            build_target tools "$CLI_ENTRY" "frame-blood-tools.exe" "CONSOLE"
            ;;
        worker)
            build_target worker "$WORKER_ENTRY" "frame-blood-worker.exe" "WINDOWS" \
                "$WORK_DIR/shims/d3d12_renderer.obj" \
                "$WORK_DIR/shims/wasapi_smtc.obj" \
                "$WORK_DIR/shims/video_win.obj" \
                "$WORK_DIR/shims/webview2_win.obj" \
                "$WORK_DIR/shims/desktop_win.obj" \
                "$WORK_DIR/shims/fb_win_runtime_worker.obj" \
                "$WORK_DIR/shims/fb_worker_live.obj" \
                "$WORK_DIR/shims/fb_win_entry_worker.obj"
            ;;
        ui)
            build_target ui "$UI_ENTRY" "frame-blood-ui.exe" "WINDOWS" \
                "$WORK_DIR/shims/desktop_win.obj" \
                "$WORK_DIR/shims/winhttp_win.obj" \
                "$WORK_DIR/shims/ui_win_host.obj" \
                "$WORK_DIR/shims/fb_win_runtime_ui.obj" \
                "$WORK_DIR/shims/fb_ui_interactive.obj" \
                "$WORK_DIR/shims/fb_win_entry_ui.obj"
            ;;
        *)
            echo "error: unknown target: $t (expected tools, worker, or ui)" >&2
            exit 1
            ;;
    esac
done

echo "==> Generating SHA256SUMS.txt and BUILD_MANIFEST.txt"
(
    cd "$OUT_DIR"
    shopt -s nullglob
    exes=(frame-blood-*.exe)
    if [[ ${#exes[@]} -gt 0 ]]; then
        sha256sum "${exes[@]}" > SHA256SUMS.txt
    fi
)

{
    echo "frame-blood Windows x64 cross-build manifest"
    echo "date_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "target: x86_64-pc-windows-msvc"
    echo "blood: $("$BLOOD" --version 2>&1 | head -n1)"
    echo "clang: $("$CLANG" --version 2>&1 | head -n1)"
    echo "lld_link: $("$LLD_LINK" --version 2>&1 | head -n1)"
    echo "xwin_sdk: 10.0.26100 (NTDDI_WIN11_GE)"
    echo "thin_lto: $USE_LTO"
    echo "cpu_arch: x86-64-v3"
    echo "cli_entry: $CLI_ENTRY"
    echo "worker_entry: $WORKER_ENTRY"
    echo "ui_entry: $UI_ENTRY"
    echo "artifacts:"
    for exe in "$OUT_DIR"/frame-blood-*.exe; do
        [[ -f "$exe" ]] && echo "  $(basename "$exe"): $(stat -c%s "$exe") bytes"
    done
} > "$OUT_DIR/BUILD_MANIFEST.txt"

if [[ "$KEEP_WORK" -eq 0 ]]; then
    echo "==> Cleaning temporary work directory ($WORK_DIR)"
    rm -rf "$WORK_DIR"
fi

echo "==> Done! Artifacts in $OUT_DIR"
ls -lh "$OUT_DIR"

#Requires -Version 5.1
<#
.SYNOPSIS
  Native Windows 10/11 x64 build script for frame-blood (MSVC/WinSDK + Clang + Blood).

.DESCRIPTION
  Builds all three PE32+ executables cleanly with zero external runtime DLL bloat
  (no libmpv-2.dll hard import, no WebView2Loader.dll hard import, no rustls/wgpu/naga):
    - dist\windows-x64\frame-blood-tools.exe   (SUBSYSTEM:CONSOLE)
    - dist\windows-x64\frame-blood-worker.exe  (SUBSYSTEM:WINDOWS, 5 C23 shims)
    - dist\windows-x64\frame-blood-ui.exe      (SUBSYSTEM:WINDOWS, 3 C23 shims)

.PARAMETER OutDir
  Output directory for built binaries and SHA256SUMS.txt.

.PARAMETER NoLto
  Disable ThinLTO when compiling IR shards and C23 shims.

.PARAMETER SkipTests
  Skip `blood test --release` before building.

.PARAMETER SignThumbprint
  Optional Authenticode certificate thumbprint passed to signtool.exe.
#>
[CmdletBinding()]
param(
    [string]$OutDir = '',
    [switch]$NoLto,
    [switch]$SkipTests,
    [string]$CliEntry = 'cli.main',
    [string]$WorkerEntry = 'worker.main',
    [string]$UiEntry = 'manager.main',
    [string]$SignThumbprint = '',
    [int]$Jobs = 0,
    [switch]$WorkerOnly
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..')).Path
if (-not $OutDir) { $OutDir = Join-Path $RepoRoot 'dist\windows-x64' }
$WorkDir = Join-Path $env:TEMP 'frame-blood-win-native'
if ($Jobs -lt 1) { $Jobs = [Math]::Max(1, [Environment]::ProcessorCount) }

function Find-Tool([string]$Name, [string[]]$Fallbacks) {
    $cmd = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    foreach ($cand in $Fallbacks) {
        if ($cand -and (Test-Path -LiteralPath $cand)) { return (Resolve-Path -LiteralPath $cand).ProviderPath }
    }
    throw "Required tool not found: $Name"
}

$Blood = Find-Tool 'blood.exe' @(
    (Join-Path $env:USERPROFILE '.blood\bin\blood.exe'),
    (Join-Path $env:LOCALAPPDATA 'Blood\bin\blood.exe')
)
$Clang = Find-Tool 'clang.exe' @(
    'C:\Program Files\LLVM\bin\clang.exe',
    'C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin\clang.exe',
    'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin\clang.exe',
    'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Tools\Llvm\x64\bin\clang.exe'
)
$LldLink = Find-Tool 'lld-link.exe' @(
    (Join-Path (Split-Path -Parent $Clang) 'lld-link.exe'),
    'C:\Program Files\LLVM\bin\lld-link.exe'
)

Write-Host "==> Toolchain:"
Write-Host "    blood   : $Blood"
Write-Host "    clang   : $Clang"
Write-Host "    lld-link: $LldLink"
Write-Host "    jobs    : $Jobs"
Write-Host "    lto     : $(-not $NoLto)"

if (-not $SkipTests) {
    Write-Host "==> Running workspace tests (blood test --release)"
    Push-Location $RepoRoot
    try {
        & $Blood test --release
        if ($LASTEXITCODE -ne 0) { throw "blood test --release failed (exit $LASTEXITCODE)" }
    } finally {
        Pop-Location
    }
}

New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$ShimDir = Join-Path $WorkDir 'shims'
if (Test-Path -LiteralPath $WorkDir) { Remove-Item -LiteralPath $WorkDir -Recurse -Force }
New-Item -ItemType Directory -Path $ShimDir -Force | Out-Null

$LtoCFlags = if ($NoLto) { @() } else { @('-flto=thin') }
$LtoLdFlags = if ($NoLto) { @() } else { @("/OPT:LLDLTOJOBS=$Jobs") }

$IrCFlags = @(
    '-c', '-O3', '-march=x86-64-v3', '-ffp-contract=off',
    '-Wno-override-module', '-ffunction-sections', '-fdata-sections', '-faddrsig',
    '-Werror=frame-larger-than', '-fms-runtime-lib=dll',
    '-ffile-compilation-dir=.', '-fdebug-compilation-dir=.',
    '--target=x86_64-pc-windows-msvc'
) + $LtoCFlags

$C23Flags = @(
    '-c', '-std=c23', '-O3', '-march=x86-64-v3',
    '-ffunction-sections', '-fdata-sections', '-fms-runtime-lib=dll',
    '--target=x86_64-pc-windows-msvc',
    '-Wall', '-Wextra', '-Werror',
    '-I', (Join-Path $RepoRoot 'pkg\render\c'),
    '-I', (Join-Path $RepoRoot 'pkg\audio\c'),
    '-I', (Join-Path $RepoRoot 'pkg\video\c'),
    '-I', (Join-Path $RepoRoot 'pkg\web\c'),
    '-I', (Join-Path $RepoRoot 'pkg\desktop\c'),
    '-I', (Join-Path $RepoRoot 'pkg\ui\c'),
    '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-DUNICODE', '-D_UNICODE', '-DCOBJMACROS'
) + $LtoCFlags

$Cpp20Flags = @(
    '-c', '-std=c++20', '-fno-exceptions', '-fno-rtti', '-O3', '-march=x86-64-v3',
    # CI runners ship a newer MSVC STL than Clang; allow the STL<string>/<vector> usage.
    '-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH',
    '-ffunction-sections', '-fdata-sections', '-fms-runtime-lib=dll',
    '--target=x86_64-pc-windows-msvc',
    '-Wall', '-Wextra', '-Werror',
    '-I', $ScriptDir,
    '-I', (Join-Path $RepoRoot 'pkg\render\c'),
    '-I', (Join-Path $RepoRoot 'pkg\audio\c'),
    '-I', (Join-Path $RepoRoot 'pkg\video\c'),
    '-I', (Join-Path $RepoRoot 'pkg\web\c'),
    '-I', (Join-Path $RepoRoot 'pkg\desktop\c'),
    '-I', (Join-Path $RepoRoot 'pkg\ui\c'),
    '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-DUNICODE', '-D_UNICODE'
) + $LtoCFlags

function Invoke-C23Compile([string]$Src, [string]$Obj, [string[]]$ExtraArgs = @()) {
    Write-Host "  [C23] $(Split-Path -Leaf $Src) -> $(Split-Path -Leaf $Obj)"
    & $Clang @C23Flags @ExtraArgs $Src '-o' $Obj
    if ($LASTEXITCODE -ne 0) { throw "C23 compile failed for $Src (exit $LASTEXITCODE)" }
}

function Invoke-Cpp20Compile([string]$Src, [string]$Obj, [string[]]$ExtraArgs = @()) {
    Write-Host "  [C++20] $(Split-Path -Leaf $Src) -> $(Split-Path -Leaf $Obj)"
    & $Clang @Cpp20Flags @ExtraArgs $Src '-o' $Obj
    if ($LASTEXITCODE -ne 0) { throw "C++20 compile failed for $Src (exit $LASTEXITCODE)" }
}

Write-Host "==> Compiling Windows x64 C23/C++20 shims"
$DesktopObj     = Join-Path $ShimDir 'desktop_win.obj'
$D3D12Obj       = Join-Path $ShimDir 'd3d12_renderer.obj'
$WasapiObj      = Join-Path $ShimDir 'wasapi_smtc.obj'
$VideoObj       = Join-Path $ShimDir 'video_win.obj'
$WebViewObj     = Join-Path $ShimDir 'webview2_win.obj'
$WinHttpObj     = Join-Path $ShimDir 'winhttp_win.obj'
$UiHostObj      = Join-Path $ShimDir 'ui_win_host.obj'
$RtWorkerObj    = Join-Path $ShimDir 'fb_win_runtime_worker.obj'
$RtUiObj        = Join-Path $ShimDir 'fb_win_runtime_ui.obj'
$WorkerLiveObj  = Join-Path $ShimDir 'fb_worker_live.obj'
$VideoD3d11Obj  = Join-Path $ShimDir 'fb_video_d3d11.obj'
$DiscoverObj    = Join-Path $ShimDir 'fb_discover.obj'
$UiInterObj     = Join-Path $ShimDir 'fb_ui_interactive.obj'
$EntryWorkerObj = Join-Path $ShimDir 'fb_win_entry_worker.obj'
$EntryUiObj     = Join-Path $ShimDir 'fb_win_entry_ui.obj'

Invoke-C23Compile (Join-Path $RepoRoot 'pkg\desktop\c\desktop_win.c') $DesktopObj
Invoke-C23Compile (Join-Path $RepoRoot 'pkg\render\c\d3d12_renderer.c') $D3D12Obj
Invoke-C23Compile (Join-Path $RepoRoot 'pkg\audio\c\wasapi_smtc.c') $WasapiObj
Invoke-C23Compile (Join-Path $RepoRoot 'pkg\video\c\video_win.c') $VideoObj
Invoke-C23Compile (Join-Path $RepoRoot 'pkg\web\c\webview2_win.c') $WebViewObj
Invoke-C23Compile (Join-Path $RepoRoot 'pkg\ui\c\winhttp_win.c') $WinHttpObj
Invoke-C23Compile (Join-Path $RepoRoot 'pkg\ui\c\ui_win_host.c') $UiHostObj
Invoke-C23Compile (Join-Path $ScriptDir 'fb_win_runtime.c') $RtWorkerObj @('-DFB_ROLE_WORKER=1')
Invoke-C23Compile (Join-Path $ScriptDir 'fb_win_runtime.c') $RtUiObj @('-DFB_ROLE_UI=1')
Invoke-Cpp20Compile (Join-Path $ScriptDir 'fb_worker_live.cpp') $WorkerLiveObj
Invoke-Cpp20Compile (Join-Path $ScriptDir 'fb_video_d3d11.cpp') $VideoD3d11Obj
Invoke-Cpp20Compile (Join-Path $ScriptDir 'fb_discover.cpp') $DiscoverObj
Invoke-Cpp20Compile (Join-Path $ScriptDir 'fb_ui_interactive.cpp') $UiInterObj
Invoke-Cpp20Compile (Join-Path $ScriptDir 'fb_win_entry.cpp') $EntryWorkerObj @('-DFB_ROLE_WORKER=1')
Invoke-Cpp20Compile (Join-Path $ScriptDir 'fb_win_entry.cpp') $EntryUiObj @('-DFB_ROLE_UI=1')

function Build-Target(
    [string]$Role,
    [string]$Entry,
    [string]$ExeName,
    [string]$Subsystem,
    [string[]]$ExtraObjs,
    [string[]]$ExtraLibs
) {
    $IrDir = Join-Path $WorkDir "ir-$Role"
    $ObjDir = Join-Path $WorkDir "obj-$Role"
    $OutExe = Join-Path $OutDir $ExeName
    New-Item -ItemType Directory -Path $IrDir -Force | Out-Null
    New-Item -ItemType Directory -Path $ObjDir -Force | Out-Null

    Write-Host "==> [$Role] Emitting LLVM IR for $Entry"
    Push-Location $RepoRoot
    try {
        & $Blood build $Entry --emit=ir --target x86_64-pc-windows-msvc -o $IrDir
        if ($LASTEXITCODE -ne 0) { throw "blood build --emit=ir failed for $Entry" }
    } finally {
        Pop-Location
    }

    $Shards = Get-ChildItem -LiteralPath $IrDir -Filter '*.ll' | Sort-Object Name
    if ($Shards.Count -eq 0) { throw "No .ll shards emitted in $IrDir" }

    Write-Host "==> [$Role] Compiling $($Shards.Count) IR shards"
    $Objs = New-Object System.Collections.Generic.List[string]
    foreach ($s in $Shards) {
        $obj = Join-Path $ObjDir ($s.Name + '.obj')
        & $Clang @IrCFlags $s.FullName '-o' $obj
        if ($LASTEXITCODE -ne 0) { throw "IR compile failed for $($s.Name)" }
        $Objs.Add($obj)
    }
    foreach ($eo in $ExtraObjs) { $Objs.Add($eo) }
    $ResFile = Join-Path $IrDir 'blood0.res'
    if (Test-Path -LiteralPath $ResFile) { $Objs.Add($ResFile) }

    $RspPath = Join-Path $WorkDir "$Role.rsp"
    $RspLines = $Objs | ForEach-Object { '"' + $_.Replace('\', '/').Replace('"', '\"') + '"' }
    [System.IO.File]::WriteAllText($RspPath, ($RspLines -join "`n") + "`n", (New-Object System.Text.UTF8Encoding($false)))

    $SysLibs = @(
        'kernel32.lib', 'synchronization.lib', 'bcrypt.lib', 'ws2_32.lib',
        'legacy_stdio_definitions.lib', 'msvcrt.lib', 'ucrt.lib', 'vcruntime.lib'
    ) + $ExtraLibs

    $LinkArgs = @(
        "/OUT:$OutExe",
        '/MACHINE:X64',
        "/SUBSYSTEM:$Subsystem",
        '/Brepro',
        '/NODEFAULTLIB:libcmt',
        '/STACK:8388608',
        '/DYNAMICBASE',
        '/HIGHENTROPYVA',
        '/NXCOMPAT',
        '/OPT:REF',
        '/OPT:SAFEICF',
        '/DEBUG:NONE',
        '/MANIFEST:NO'
    ) + $LtoLdFlags

    if ($Subsystem -eq 'WINDOWS') {
        $LinkArgs += '/ENTRY:wWinMainCRTStartup'
    }
    if ($Role -eq 'worker' -or $Role -eq 'ui') {
        $LinkArgs += @(
            "/IMPLIB:$(Join-Path $WorkDir "$Role.lib")",
            '/EXPORT:fb_win_runtime_info',
            '/EXPORT:fb_win_runtime_get_shims',
            '/EXPORT:fb_win_runtime_find_shim'
        )
    }

    Write-Host "==> [$Role] Linking $OutExe"
    & $LldLink @LinkArgs "@$RspPath" @SysLibs
    if ($LASTEXITCODE -ne 0) { throw "lld-link failed for $ExeName (exit $LASTEXITCODE)" }

    if ($SignThumbprint) {
        $SignTool = Find-Tool 'signtool.exe' @()
        & $SignTool sign /sha1 $SignThumbprint /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 $OutExe
        if ($LASTEXITCODE -ne 0) { throw "signtool failed for $ExeName" }
    }

    $Len = (Get-Item -LiteralPath $OutExe).Length
    Write-Host ("    OK: {0} ({1:N0} bytes)" -f $ExeName, $Len)
}

if (-not $WorkerOnly) {
    Build-Target -Role 'tools' -Entry $CliEntry -ExeName 'frame-blood-tools.exe' -Subsystem 'CONSOLE' `
        -ExtraObjs @() -ExtraLibs @()
}

Build-Target -Role 'worker' -Entry $WorkerEntry -ExeName 'frame-blood-worker.exe' -Subsystem 'WINDOWS' `
    -ExtraObjs @($D3D12Obj, $WasapiObj, $VideoObj, $WebViewObj, $DesktopObj, $RtWorkerObj, $WorkerLiveObj, $VideoD3d11Obj, $EntryWorkerObj) `
    -ExtraLibs @('user32.lib', 'gdi32.lib', 'winmm.lib', 'shell32.lib', 'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'advapi32.lib', 'd3d11.lib', 'd3d12.lib', 'dxgi.lib', 'dxguid.lib', 'd2d1.lib', 'windowscodecs.lib', 'mf.lib', 'mfplat.lib', 'mfreadwrite.lib', 'mfuuid.lib')

if (-not $WorkerOnly) {
    Build-Target -Role 'ui' -Entry $UiEntry -ExeName 'frame-blood-ui.exe' -Subsystem 'WINDOWS' `
        -ExtraObjs @($DesktopObj, $WinHttpObj, $UiHostObj, $RtUiObj, $UiInterObj, $DiscoverObj, $EntryUiObj) `
        -ExtraLibs @('user32.lib', 'gdi32.lib', 'winmm.lib', 'shell32.lib', 'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'advapi32.lib', 'comdlg32.lib', 'dwmapi.lib', 'd3d12.lib', 'dxgi.lib', 'dxguid.lib', 'd2d1.lib', 'dwrite.lib', 'windowscodecs.lib', 'winhttp.lib')
}

Write-Host "==> Writing SHA256SUMS.txt"
$SumLines = Get-ChildItem -LiteralPath $OutDir -Filter 'frame-blood-*.exe' | Sort-Object Name | ForEach-Object {
    $h = ''
    if (Get-Command Get-FileHash -ErrorAction SilentlyContinue) {
        $h = (Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash.ToLowerInvariant()
    } else {
        $h = ((certutil -hashfile $_.FullName SHA256 | Select-String '^[0-9a-fA-F]{64}$').Line).ToLowerInvariant()
    }
    "$h  $($_.Name)"
}
[System.IO.File]::WriteAllText((Join-Path $OutDir 'SHA256SUMS.txt'), ($SumLines -join "`n") + "`n", (New-Object System.Text.UTF8Encoding($false)))

Remove-Item -LiteralPath $WorkDir -Recurse -Force
Write-Host "==> Build complete: $OutDir"

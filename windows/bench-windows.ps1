#Requires -Version 5.1
<#
.SYNOPSIS
  One-command Windows 10/11 side-by-side benchmark harness: frame-blood vs frame-rust.

.DESCRIPTION
  Compares cold load latency, Working Set, Private Commit, peak memory, CLI fixture throughput,
  and optional DX12 GPU frame time / PresentMon 30/60 FPS pacing percentiles (p50/p95/p99).
  Emits both JSON (`bench-windows-results.json`) and a concise Markdown comparison table.

.PARAMETER BloodDir
  Directory containing frame-blood-{tools,worker,ui}.exe (default: dist\windows-x64).

.PARAMETER RustDir
  Directory containing frame-rust.exe and bin\frame-tools.exe.

.PARAMETER FixtureDir
  Path to bench\fixtures\data directory.

.PARAMETER OutJson
  Destination JSON report path.

.PARAMETER DurationSec
  Sampling window per worker run (default: 10 seconds).

.PARAMETER TargetFps
  Target FPS pacing modes to evaluate (default: 30, 60).
#>
[CmdletBinding()]
param(
    [string]$BloodDir = '',
    [string]$RustDir = '',
    [string]$FixtureDir = '',
    [string]$OutJson = '',
    [string]$PresentMonExe = '',
    [int]$DurationSec = 10,
    [int[]]$TargetFps = @(30, 60),
    [int]$Warmups = 1,
    [int]$Repeats = 3
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..')).Path
if (-not $BloodDir) { $BloodDir = Join-Path $RepoRoot 'dist\windows-x64' }
if (-not $FixtureDir) { $FixtureDir = Join-Path $RepoRoot 'bench\fixtures\data' }
if (-not $OutJson) { $OutJson = Join-Path $ScriptDir 'bench-windows-results.json' }

$FbTools  = Join-Path $BloodDir 'frame-blood-tools.exe'
$FbWorker = Join-Path $BloodDir 'frame-blood-worker.exe'
$FbUi     = Join-Path $BloodDir 'frame-blood-ui.exe'
$FrUi     = if ($RustDir) { Join-Path $RustDir 'frame-rust.exe' } else { '' }
$FrTools  = if ($RustDir) { Join-Path $RustDir 'bin\frame-tools.exe' } else { '' }

function Get-Percentile([double[]]$Values, [double]$P) {
    if (-not $Values -or $Values.Count -eq 0) { return 0.0 }
    $sorted = @($Values | Sort-Object)
    $idx = [Math]::Min($sorted.Count - 1, [Math]::Max(0, [int][Math]::Ceiling(($P / 100.0) * $sorted.Count) - 1))
    return [double]$sorted[$idx]
}

function Get-FileSizeMB([string]$Path) {
    if ($Path -and (Test-Path -LiteralPath $Path)) {
        return [Math]::Round(((Get-Item -LiteralPath $Path).Length / 1MB), 3)
    }
    return $null
}

function Measure-CliCommand([string]$Label, [string]$Exe, [string[]]$CmdArgs) {
    if (-not (Test-Path -LiteralPath $Exe)) { return $null }
    for ($w = 0; $w -lt $Warmups; $w++) {
        & $Exe @CmdArgs | Out-Null
    }
    $timesMs = New-Object System.Collections.Generic.List[double]
    $peakWsMb = 0.0
    $peakPrivMb = 0.0
    for ($i = 0; $i -lt $Repeats; $i++) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $p = Start-Process -FilePath $Exe -ArgumentList $CmdArgs -NoNewWindow -PassThru
        while (-not $p.HasExited) {
            try {
                $p.Refresh()
                $ws = $p.WorkingSet64 / 1MB
                $priv = $p.PrivateMemorySize64 / 1MB
                if ($ws -gt $peakWsMb) { $peakWsMb = $ws }
                if ($priv -gt $peakPrivMb) { $peakPrivMb = $priv }
            } catch { }
            Start-Sleep -Milliseconds 10
        }
        $sw.Stop()
        $p.WaitForExit()
        if ($p.ExitCode -ne 0) {
            Write-Warning "$Label exited with code $($p.ExitCode)"
        }
        $timesMs.Add($sw.Elapsed.TotalMilliseconds)
    }
    $arr = $timesMs.ToArray()
    return [ordered]@{
        label = $Label
        exe = (Split-Path -Leaf $Exe)
        median_ms = [Math]::Round((Get-Percentile $arr 50), 2)
        p95_ms = [Math]::Round((Get-Percentile $arr 95), 2)
        peak_working_set_mb = [Math]::Round($peakWsMb, 2)
        peak_private_commit_mb = [Math]::Round($peakPrivMb, 2)
    }
}

function Measure-ProcessSample([string]$Label, [string]$Exe, [string[]]$CmdArgs, [int]$Seconds, [int]$Fps) {
    if (-not (Test-Path -LiteralPath $Exe)) { return $null }
    $wsSamples = New-Object System.Collections.Generic.List[double]
    $privSamples = New-Object System.Collections.Generic.List[double]
    $cpuStart = 0.0
    $pmCsv = $null
    $pmProc = $null

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $startParams = @{ FilePath = $Exe; PassThru = $true }
    if ($CmdArgs -and $CmdArgs.Count -gt 0) { $startParams['ArgumentList'] = $CmdArgs }
    $p = Start-Process @startParams
    $coldLoadMs = $null

    try {
        while ($null -eq $coldLoadMs -and $sw.Elapsed.TotalSeconds -lt 10.0 -and -not $p.HasExited) {
            $p.Refresh()
            if ($p.MainWindowHandle -ne [IntPtr]::Zero -or $sw.Elapsed.TotalMilliseconds -ge 250) {
                $coldLoadMs = [Math]::Round($sw.Elapsed.TotalMilliseconds, 2)
            } else {
                Start-Sleep -Milliseconds 10
            }
        }
        if ($PresentMonExe -and (Test-Path -LiteralPath $PresentMonExe) -and -not $p.HasExited) {
            $pmCsv = Join-Path $env:TEMP ("pm-{0}-{1}.csv" -f $Label, $p.Id)
            $pmProc = Start-Process -FilePath $PresentMonExe -ArgumentList @(
                '--process_id', $p.Id,
                '--output_file', $pmCsv,
                '--timed', $Seconds,
                '--terminate_after_timed',
                '--no_console_stats'
            ) -PassThru -WindowStyle Hidden
        }
        $p.Refresh()
        try { $cpuStart = [System.Diagnostics.Process]::GetProcessById($p.Id).TotalProcessorTime.TotalMilliseconds }
        catch { $cpuStart = $p.TotalProcessorTime.TotalMilliseconds }
        $baselineWebviewPids = @(Get-Process -Name 'msedgewebview2' -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })
        $endTime = (Get-Date).AddSeconds($Seconds)
        while ((Get-Date) -lt $endTime -and -not $p.HasExited) {
            try {
                $p.Refresh()
                $ws = $p.WorkingSet64 / 1MB
                $priv = $p.PrivateMemorySize64 / 1MB
                if ($Label -like 'fr-ui-*') {
                    $wvProcs = Get-Process -Name 'msedgewebview2' -ErrorAction SilentlyContinue | Where-Object { $baselineWebviewPids -notcontains $_.Id }
                    foreach ($wv in $wvProcs) {
                        try {
                            $ws += $wv.WorkingSet64 / 1MB
                            $priv += $wv.PrivateMemorySize64 / 1MB
                        } catch { }
                    }
                }
                $wsSamples.Add($ws)
                $privSamples.Add($priv)
            } catch { }
            Start-Sleep -Milliseconds 200
        }
        $cpuEnd = $cpuStart
        if (-not $p.HasExited) {
            try { $cpuEnd = [System.Diagnostics.Process]::GetProcessById($p.Id).TotalProcessorTime.TotalMilliseconds }
            catch { try { $p.Refresh(); $cpuEnd = $p.TotalProcessorTime.TotalMilliseconds } catch { } }
        }
    } finally {
        if ($pmProc -and -not $pmProc.HasExited) {
            [void]$pmProc.WaitForExit(3000)
            if (-not $pmProc.HasExited) { $pmProc.Kill() }
        }
        if (-not $p.HasExited) {
            try { $p.CloseMainWindow() | Out-Null; [void]$p.WaitForExit(1500) } catch { }
            if (-not $p.HasExited) { $p.Kill() }
        }
    }

    $frameStats = $null
    if ($pmCsv -and (Test-Path -LiteralPath $pmCsv)) {
        try {
            $rows = Import-Csv -LiteralPath $pmCsv
            $msBetween = @($rows | ForEach-Object { if ($_.MsBetweenPresents) { [double]$_.MsBetweenPresents } })
            $gpuTime = @($rows | ForEach-Object { if ($_.MsGPUBusy) { [double]$_.MsGPUBusy } elseif ($_.GpuTime) { [double]$_.GpuTime } })
            $frameStats = [ordered]@{
                presents = $rows.Count
                frame_p50_ms = [Math]::Round((Get-Percentile $msBetween 50), 3)
                frame_p95_ms = [Math]::Round((Get-Percentile $msBetween 95), 3)
                frame_p99_ms = [Math]::Round((Get-Percentile $msBetween 99), 3)
                gpu_busy_p50_ms = [Math]::Round((Get-Percentile $gpuTime 50), 3)
                gpu_busy_p95_ms = [Math]::Round((Get-Percentile $gpuTime 95), 3)
            }
        } catch {
            Write-Warning "Failed to parse PresentMon CSV $pmCsv : $_"
        } finally {
            Remove-Item -LiteralPath $pmCsv -Force -ErrorAction SilentlyContinue
        }
    }

    $wsArr = $wsSamples.ToArray()
    $privArr = $privSamples.ToArray()
    return [ordered]@{
        label = $Label
        target_fps = $Fps
        cold_load_ms = $coldLoadMs
        working_set_p50_mb = [Math]::Round((Get-Percentile $wsArr 50), 2)
        working_set_max_mb = [Math]::Round((Get-Percentile $wsArr 100), 2)
        private_commit_p50_mb = [Math]::Round((Get-Percentile $privArr 50), 2)
        private_commit_max_mb = [Math]::Round((Get-Percentile $privArr 100), 2)
        cpu_ms_per_sec = [Math]::Round((($cpuEnd - $cpuStart) / [Math]::Max(1, $Seconds)), 2)
        presentmon = $frameStats
    }
}

Write-Host "==> Gathering OS / Hardware / Binary Size Metadata"
$Os = Get-CimInstance Win32_OperatingSystem
$Cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
$Gpus = @(Get-CimInstance Win32_VideoController | ForEach-Object { $_.Name })

$Results = [ordered]@{
    timestamp_utc = (Get-Date).ToUniversalTime().ToString('o')
    os = "$($Os.Caption) ($($Os.BuildNumber))"
    cpu = $Cpu.Name
    gpus = $Gpus
    binary_sizes_mb = [ordered]@{
        frame_blood_tools_exe  = Get-FileSizeMB $FbTools
        frame_blood_worker_exe = Get-FileSizeMB $FbWorker
        frame_blood_ui_exe     = Get-FileSizeMB $FbUi
        frame_rust_ui_exe      = Get-FileSizeMB $FrUi
        frame_rust_tools_exe   = Get-FileSizeMB $FrTools
        frame_rust_libmpv_dll  = if ($RustDir) { Get-FileSizeMB (Join-Path $RustDir 'bin\libmpv-2.dll') } else { $null }
    }
    cli_benchmarks = @()
    runtime_benchmarks = @()
    gpu_benchmark = $null
    ratios = [ordered]@{}
}

$PkgPath = Join-Path $FixtureDir 'sample.pkg'
$ScenePath = Join-Path $FixtureDir 'scene'
$Moc3Path = Join-Path $FixtureDir 'live2d\sample.moc3'
$LibPath = Join-Path $FixtureDir 'ui\library_500.json'
$VideoPath = Join-Path $FixtureDir 'video\clip_1080p30.mp4'
$TmpExtractFb = Join-Path $env:TEMP 'fb-bench-extract'
$TmpExtractFr = Join-Path $env:TEMP 'fr-bench-extract'
$TmpScenePng = Join-Path $env:TEMP 'fb-bench-scene.png'
$TmpLive2dPng = Join-Path $env:TEMP 'fb-bench-live2d.png'
$TmpGpuJson = Join-Path $env:TEMP 'fb-bench-gpu.json'

if (Test-Path -LiteralPath $FbTools) {
    $r = Measure-CliCommand 'fb-version' $FbTools @('--version')
    if ($r) { $Results.cli_benchmarks += $r }
}
if ($FrTools -and (Test-Path -LiteralPath $FrTools)) {
    $r2 = Measure-CliCommand 'fr-version' $FrTools @('--version')
    if ($r2) { $Results.cli_benchmarks += $r2 }
}

if (Test-Path -LiteralPath $PkgPath) {
    New-Item -ItemType Directory -Path $TmpExtractFb -Force | Out-Null
    $r = Measure-CliCommand 'fb-pkg-extract' $FbTools @('pkg-extract', $PkgPath, $TmpExtractFb)
    if ($r) { $Results.cli_benchmarks += $r }
    if ($FrTools -and (Test-Path -LiteralPath $FrTools)) {
        New-Item -ItemType Directory -Path $TmpExtractFr -Force | Out-Null
        $r2 = Measure-CliCommand 'fr-pkg-extract' $FrTools @('pkg-extract', $PkgPath, $TmpExtractFr)
        if ($r2) { $Results.cli_benchmarks += $r2 }
    }
    Remove-Item -LiteralPath $TmpExtractFb, $TmpExtractFr -Recurse -Force -ErrorAction SilentlyContinue
}

if (Test-Path -LiteralPath $ScenePath) {
    $r = Measure-CliCommand 'fb-scene-dump' $FbTools @('scene-dump', $ScenePath)
    if ($r) { $Results.cli_benchmarks += $r }
    if ($FrTools -and (Test-Path -LiteralPath $FrTools)) {
        $r2 = Measure-CliCommand 'fr-scene-dump' $FrTools @('scene-dump', $ScenePath)
        if ($r2) { $Results.cli_benchmarks += $r2 }
    }
    $r3 = Measure-CliCommand 'fb-render-scene' $FbTools @('render-scene', $ScenePath, '--out', $TmpScenePng, '--size', '320x180')
    if ($r3) { $Results.cli_benchmarks += $r3 }
    Remove-Item -LiteralPath $TmpScenePng -Force -ErrorAction SilentlyContinue
}

if (Test-Path -LiteralPath $Moc3Path) {
    $r = Measure-CliCommand 'fb-render-live2d' $FbTools @('render-live2d', $Moc3Path, '--out', $TmpLive2dPng, '--size', '256x256')
    if ($r) { $Results.cli_benchmarks += $r }
    Remove-Item -LiteralPath $TmpLive2dPng -Force -ErrorAction SilentlyContinue
}

foreach ($fps in $TargetFps) {
    if ((Test-Path -LiteralPath $FbWorker) -and (Test-Path -LiteralPath $ScenePath)) {
        $r = Measure-ProcessSample "fb-worker-${fps}fps" $FbWorker @($ScenePath, '--fps', "$fps", '--seconds', '600', '--no-pause', '--no-tray') $DurationSec $fps
        if ($r) { $Results.runtime_benchmarks += $r }
    }
    if ($FrTools -and (Test-Path -LiteralPath $FrTools) -and (Test-Path -LiteralPath $ScenePath)) {
        $r2 = Measure-ProcessSample "fr-worker-${fps}fps" $FrTools @('run-scene', $ScenePath, '--fps', "$fps") $DurationSec $fps
        if ($r2) { $Results.runtime_benchmarks += $r2 }
    }
}

# Live video wallpaper: 1080p30 H.264, 1 monitor (frame-rust --synthetic pins 1x 1920x1080).
if ((Test-Path -LiteralPath $FbWorker) -and (Test-Path -LiteralPath $VideoPath)) {
    $r = Measure-ProcessSample "fb-video-30fps" $FbWorker @($VideoPath, '--fps', '30', '--seconds', '600', '--no-pause', '--no-tray') $DurationSec 30
    if ($r) { $Results.runtime_benchmarks += $r }
}
if ($FrTools -and (Test-Path -LiteralPath $FrTools) -and (Test-Path -LiteralPath $VideoPath)) {
    $r2 = Measure-ProcessSample "fr-video-30fps" $FrTools @('run-video', $VideoPath, '--fps', '30', '--seconds', '600', '--no-pause', '--synthetic') $DurationSec 30
    if ($r2) { $Results.runtime_benchmarks += $r2 }
}

if ((Test-Path -LiteralPath $FbUi) -and (Test-Path -LiteralPath $LibPath)) {
    $r = Measure-ProcessSample 'fb-ui-idle' $FbUi @('--library', $LibPath, '--headless-ticks', '120', '--close-to-tray') $DurationSec 60
    if ($r) { $Results.runtime_benchmarks += $r }
}
if ($FrUi -and (Test-Path -LiteralPath $FrUi)) {
    $r2 = Measure-ProcessSample 'fr-ui-idle' $FrUi @() $DurationSec 60
    if ($r2) { $Results.runtime_benchmarks += $r2 }
}

if (Test-Path -LiteralPath $FbWorker) {
    Write-Host "==> Running D3D12 / DXGI VRAM headless benchmark (1920x1080, 120 frames)"
    Remove-Item -LiteralPath $TmpGpuJson -Force -ErrorAction SilentlyContinue
    $gp = Start-Process -FilePath $FbWorker -ArgumentList @('--bench-gpu', '120', '--bench-gpu-out', $TmpGpuJson) -Wait -PassThru -NoNewWindow
    if ($gp.ExitCode -eq 0 -and (Test-Path -LiteralPath $TmpGpuJson)) {
        $Results.gpu_benchmark = Get-Content -LiteralPath $TmpGpuJson -Raw | ConvertFrom-Json
    } else {
        Write-Warning "GPU benchmark exited with code $($gp.ExitCode)"
    }
    Remove-Item -LiteralPath $TmpGpuJson -Force -ErrorAction SilentlyContinue
}

function Find-ByLabel($List, [string]$Name) {
    foreach ($x in $List) { if ($x.label -eq $Name) { return $x } }
    return $null
}

foreach ($pair in @(
    @('version', 'fb-version', 'fr-version'),
    @('pkg-extract', 'fb-pkg-extract', 'fr-pkg-extract'),
    @('scene-dump', 'fb-scene-dump', 'fr-scene-dump')
)) {
    $a = Find-ByLabel $Results.cli_benchmarks $pair[1]
    $b = Find-ByLabel $Results.cli_benchmarks $pair[2]
    if ($a -and $b -and $a.median_ms -gt 0) {
        $Results.ratios[$pair[0]] = [ordered]@{
            speedup_x = [Math]::Round(($b.median_ms / $a.median_ms), 2)
            ram_ratio_x = if ($a.peak_working_set_mb -gt 0) { [Math]::Round(($b.peak_working_set_mb / $a.peak_working_set_mb), 2) } else { $null }
        }
    }
}

foreach ($pair in @(
    @('worker-30fps', 'fb-worker-30fps', 'fr-worker-30fps'),
    @('worker-60fps', 'fb-worker-60fps', 'fr-worker-60fps'),
    @('video-30fps', 'fb-video-30fps', 'fr-video-30fps'),
    @('ui-idle', 'fb-ui-idle', 'fr-ui-idle')
)) {
    $a = Find-ByLabel $Results.runtime_benchmarks $pair[1]
    $b = Find-ByLabel $Results.runtime_benchmarks $pair[2]
    if ($a -and $b) {
        $Results.ratios[$pair[0]] = [ordered]@{
            ws_reduction_x = if ($a.working_set_p50_mb -gt 0) { [Math]::Round(($b.working_set_p50_mb / $a.working_set_p50_mb), 2) } else { $null }
            private_reduction_x = if ($a.private_commit_p50_mb -gt 0) { [Math]::Round(($b.private_commit_p50_mb / $a.private_commit_p50_mb), 2) } else { $null }
            cpu_reduction_x = if ($a.cpu_ms_per_sec -gt 0) { [Math]::Round(($b.cpu_ms_per_sec / $a.cpu_ms_per_sec), 2) } else { $null }
        }
    }
}

$JsonText = $Results | ConvertTo-Json -Depth 6
[System.IO.File]::WriteAllText($OutJson, $JsonText, (New-Object System.Text.UTF8Encoding($false)))

Write-Host ""
Write-Host "=== frame-blood vs frame-rust Windows Benchmark Summary ==="
Write-Host ("OS: {0} | CPU: {1} | GPU: {2}" -f $Results.os, $Results.cpu, ($Results.gpus -join ', '))
Write-Host ""
Write-Host "| CLI | Median (ms) | p95 (ms) | Peak WS (MB) | Peak Priv (MB) |"
Write-Host "|---|---:|---:|---:|---:|"
foreach ($item in $Results.cli_benchmarks) {
    Write-Host ("| {0} | {1} | {2} | {3} | {4} |" -f `
        $item.label, $item.median_ms, $item.p95_ms, $item.peak_working_set_mb, $item.peak_private_commit_mb)
}
Write-Host ""
Write-Host "| Runtime | Working Set p50 (MB) | Private Commit p50 (MB) | Cold Load (ms) | CPU ms/s | Frame p99 (ms) |"
Write-Host "|---|---:|---:|---:|---:|---:|"
foreach ($item in $Results.runtime_benchmarks) {
    $p99 = if ($item.presentmon) { $item.presentmon.frame_p99_ms } else { 'n/a' }
    Write-Host ("| {0} | {1} | {2} | {3} | {4} | {5} |" -f `
        $item.label, $item.working_set_p50_mb, $item.private_commit_p50_mb, $item.cold_load_ms, $item.cpu_ms_per_sec, $p99)
}
if ($Results.gpu_benchmark) {
    $g = $Results.gpu_benchmark
    Write-Host ""
    Write-Host ("GPU D3D12 (WARP={0}, {1}:{2}): {3} FPS | mean={4} ms p50={5} ms p95={6} ms p99={7} ms | VRAM active={8} MB paused={9} MB" -f `
        $g.is_warp, $g.adapter_vendor_id, $g.adapter_device_id, $g.fps, $g.frame_mean_ms, $g.frame_p50_ms, $g.frame_p95_ms, $g.frame_p99_ms, $g.active_vram_mb, $g.paused_vram_mb)
}
Write-Host ""
Write-Host "Saved JSON results to: $OutJson"

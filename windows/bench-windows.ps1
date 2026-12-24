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
    $p = Start-Process -FilePath $Exe -ArgumentList $CmdArgs -PassThru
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
        $cpuStart = $p.TotalProcessorTime.TotalMilliseconds
        $endTime = (Get-Date).AddSeconds($Seconds)
        while ((Get-Date) -lt $endTime -and -not $p.HasExited) {
            try {
                $p.Refresh()
                $wsSamples.Add($p.WorkingSet64 / 1MB)
                $privSamples.Add($p.PrivateMemorySize64 / 1MB)
            } catch { }
            Start-Sleep -Milliseconds 200
        }
        $cpuEnd = $cpuStart
        if (-not $p.HasExited) {
            try { $p.Refresh(); $cpuEnd = $p.TotalProcessorTime.TotalMilliseconds } catch { }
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
}

$PkgPath = Join-Path $FixtureDir 'sample.pkg'
$ScenePath = Join-Path $FixtureDir 'scene'
$LibPath = Join-Path $FixtureDir 'ui\library_500.json'
$TmpExtractFb = Join-Path $env:TEMP 'fb-bench-extract'
$TmpExtractFr = Join-Path $env:TEMP 'fr-bench-extract'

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
}

foreach ($fps in $TargetFps) {
    if ((Test-Path -LiteralPath $FbWorker) -and (Test-Path -LiteralPath $ScenePath)) {
        $r = Measure-ProcessSample "fb-worker-${fps}fps" $FbWorker @($ScenePath, '--fps', "$fps", '--seconds', "$DurationSec", '--no-pause', '--no-tray') $DurationSec $fps
        if ($r) { $Results.runtime_benchmarks += $r }
    }
    if ($FrTools -and (Test-Path -LiteralPath $FrTools) -and (Test-Path -LiteralPath $ScenePath)) {
        $r2 = Measure-ProcessSample "fr-worker-${fps}fps" $FrTools @('run', $ScenePath, '--fps', "$fps") $DurationSec $fps
        if ($r2) { $Results.runtime_benchmarks += $r2 }
    }
}

if ((Test-Path -LiteralPath $FbUi) -and (Test-Path -LiteralPath $LibPath)) {
    $r = Measure-ProcessSample 'fb-ui-idle' $FbUi @('--library', $LibPath, '--headless-ticks', '120', '--close-to-tray') $DurationSec 60
    if ($r) { $Results.runtime_benchmarks += $r }
}
if ($FrUi -and (Test-Path -LiteralPath $FrUi)) {
    $r2 = Measure-ProcessSample 'fr-ui-idle' $FrUi @() $DurationSec 60
    if ($r2) { $Results.runtime_benchmarks += $r2 }
}

$JsonText = $Results | ConvertTo-Json -Depth 6
[System.IO.File]::WriteAllText($OutJson, $JsonText, (New-Object System.Text.UTF8Encoding($false)))

Write-Host ""
Write-Host "=== frame-blood vs frame-rust Windows Benchmark Summary ==="
Write-Host ("OS: {0} | CPU: {1} | GPU: {2}" -f $Results.os, $Results.cpu, ($Results.gpus -join ', '))
Write-Host ""
Write-Host "| Metric | Working Set p50 (MB) | Private Commit p50 (MB) | Cold Load (ms) | CPU ms/s | Frame p99 (ms) |"
Write-Host "|---|---:|---:|---:|---:|---:|"
foreach ($item in $Results.runtime_benchmarks) {
    $p99 = if ($item.presentmon) { $item.presentmon.frame_p99_ms } else { 'n/a' }
    Write-Host ("| {0} | {1} | {2} | {3} | {4} | {5} |" -f `
        $item.label, $item.working_set_p50_mb, $item.private_commit_p50_mb, $item.cold_load_ms, $item.cpu_ms_per_sec, $p99)
}
Write-Host ""
Write-Host "Saved JSON results to: $OutJson"

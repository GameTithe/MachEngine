[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Cli,
    [Parameter(Mandatory)][string]$AssetCook,
    [Parameter(Mandatory)][string]$PreparedProjects,
    [Parameter(Mandatory)][string]$Output,
    [ValidateRange(1, 10)][int]$Repeats = 3,
    [ValidateRange(0, 60)][int]$WarmupSeconds = 10,
    [ValidateRange(1, 600)][int]$MeasureSeconds = 60,
    [ValidateRange(1, 600)][int]$SoakSeconds = 600
)

$ErrorActionPreference = 'Stop'
$cliPath = (Resolve-Path -LiteralPath $Cli).Path
$cookPath = (Resolve-Path -LiteralPath $AssetCook).Path
$projectsFile = (Resolve-Path -LiteralPath $PreparedProjects).Path
$outputPath = [IO.Path]::GetFullPath($Output)
$runDirectory = Join-Path $outputPath ([Guid]::NewGuid().ToString('N').Substring(0, 12))
$reports = Join-Path $runDirectory 'reports'
[void][IO.Directory]::CreateDirectory($reports)
$reportFile = Join-Path $reports 'render_metrics.json'
$utf8 = [Text.UTF8Encoding]::new($false)

function Get-Digest([string]$FilePath) {
    (Get-FileHash -Algorithm SHA256 -LiteralPath $FilePath).Hash.ToLowerInvariant()
}

function Invoke-Native([string]$Executable, [string[]]$Arguments, [string]$Label) {
    $stderrPath = Join-Path $runDirectory "$Label.stderr.log"
    $stdoutPath = Join-Path $runDirectory "$Label.json"
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $response = & $Executable @Arguments 2> $stderrPath
    $exitCode = $LASTEXITCODE
    $timer.Stop()
    $json = $response -join [Environment]::NewLine
    [IO.File]::WriteAllText($stdoutPath, $json, $utf8)
    $parsed = $json | ConvertFrom-Json
    if ($exitCode -ne 0 -or $parsed.status -ne 'succeeded') {
        throw "$Label failed with exit code $exitCode. See $stdoutPath and $stderrPath"
    }
    @{
        Result = $parsed.result
        ProcessMs = $timer.Elapsed.TotalMilliseconds
        Stdout = $stdoutPath
        Stderr = $stderrPath
    }
}

function Save-Report {
    $json = $report | ConvertTo-Json -Depth 100
    [IO.File]::WriteAllText($reportFile, $json + [Environment]::NewLine, $utf8)
}

function Measure-AssetCook([pscustomobject]$Case) {
    $cookProject = Join-Path $runDirectory 'cook-input'
    $assetDirectory = Join-Path $cookProject 'assets'
    [void][IO.Directory]::CreateDirectory($assetDirectory)
    Copy-Item -LiteralPath (Join-Path $Case.project 'project.maha.json') -Destination $cookProject
    Copy-Item -LiteralPath (Join-Path $Case.project 'assets/arena') -Destination $assetDirectory -Recurse
    $arguments = @('cook', '--project', $cookProject, '--source', 'assets/arena/combatant.gltf',
        '--variants', 'assets/arena/combatant.variants.json', '--style', 'toon')
    $cold = Invoke-Native $cookPath $arguments 'cook-cold'
    $warm = Invoke-Native $cookPath $arguments 'cook-warm'
    if ($cold.Result.cache_hit -ne $false -or $warm.Result.cache_hit -ne $true -or
        $cold.Result.key -ne $warm.Result.key -or !$cold.Result.key) {
        throw 'Cold and warm asset cook did not produce the same ready cache key'
    }
    @{
        input_sha256 = Get-Digest (Join-Path $cookProject 'assets/arena/combatant.gltf')
        material_variant_sha256 = Get-Digest (Join-Path $cookProject 'assets/arena/combatant.variants.json')
        cache_key = $cold.Result.key
        cold_process_ms = $cold.ProcessMs
        warm_process_ms = $warm.ProcessMs
        cold_log = $cold.Stdout
        warm_log = $warm.Stdout
    }
}

function Measure-Preset([pscustomobject]$Case, [int]$Repeat, [int]$Warmup, [int]$Duration, [switch]$Debug) {
    $label = if ($Debug) { "soak-$($Case.preset)" } else { "$Repeat-$($Case.preset)" }
    if ((Get-Digest $Case.artifact) -ne $Case.artifact_sha256 -or (Get-Digest $Case.built_lock) -ne $Case.built_lock_sha256) {
        throw "Prepared build evidence changed for $($Case.preset)"
    }
    $capture = Join-Path $runDirectory "$label.bmp"
    $arguments = @('run', '--project', $Case.project, '--benchmark', "$Duration", '--warmup', "$Warmup", '--capture', $capture)
    if ($Debug) { $arguments += '--gpu-debug' }
    Write-Host "Measuring $label"
    $native = Invoke-Native $cliPath $arguments $label
    $result = $native.Result
    $metrics = $result.benchmark
    $presetParts = $Case.preset.Split('.')
    if ($result.engine_build_id -ne $Case.artifact_sha256 -or $result.build_id -ne $Case.build_id -or
        $result.built_lock_sha256 -ne $Case.built_lock_sha256 -or $result.source_revision -ne $Case.source_revision -or
        $result.source_dirty -ne $false -or $result.camera.provider -ne "maha.camera.$($presetParts[1])" -or
        $result.render_style.provider -ne "maha.render.$($presetParts[2])") {
        throw "Unexpected Player identity for $label"
    }
    if ($metrics.width -ne 1920 -or $metrics.height -ne 1080 -or $metrics.vsync -ne $false -or
        $metrics.actual_warmup_seconds -lt $Warmup -or $metrics.actual_benchmark_seconds -lt $Duration -or
        $metrics.cpu_samples -lt 1 -or $metrics.gpu_samples -ne $metrics.cpu_samples -or
        $metrics.cpu_frame_p50_ms -le 0 -or $metrics.cpu_frame_p95_ms -lt $metrics.cpu_frame_p50_ms -or
        $metrics.gpu_frame_p50_ms -le 0 -or $metrics.gpu_frame_p95_ms -lt $metrics.gpu_frame_p50_ms -or
        $metrics.local_memory_peak_bytes -le 0 -or $metrics.startup_ms -le 0 -or $metrics.shader_compile_ms -le 0 -or
        !$metrics.adapter -or !$metrics.camera_path -or $result.gpu.errors -ne 0 -or
        $result.gpu.debug_layer -ne [bool]$Debug -or !$result.arena.process_id) {
        throw "Missing or invalid measured evidence for $label. See $($native.Stdout)"
    }
    $nativeLog = Join-Path $runDirectory "$label.player.log"
    Copy-Item -LiteralPath $result.run_diagnostics -Destination $nativeLog
    $scene = Join-Path $Case.project 'primitive.scene.json'
    @{
        preset = $Case.preset
        repeat = $Repeat
        player_pid = $result.arena.process_id
        process_ms = $native.ProcessMs
        engine_build_id = $result.engine_build_id
        build_id = $result.build_id
        built_lock_sha256 = $result.built_lock_sha256
        selected_lock_sha256 = $result.lock_sha256
        source_revision = $result.source_revision
        toolchain_lock_sha256 = $result.toolchain_lock_hash
        scene_sha256 = Get-Digest $scene
        capture_path = $capture
        capture_sha256 = Get-Digest $capture
        gpu_debug = $result.gpu.debug_layer
        gpu_errors = $result.gpu.errors
        player_log = $nativeLog
        cli_report = $native.Stdout
        metrics = $metrics
    }
}

function Compare-CameraPath($First, $Second) {
    if ($First.metrics.camera_path -ne $Second.metrics.camera_path -or $First.scene_sha256 -ne $Second.scene_sha256) {
        throw "Fixture or camera path changed between $($First.preset) and $($Second.preset)"
    }
    $byTick = @{}
    foreach ($sample in $First.metrics.camera_samples) {
        $byTick[[long]$sample.tick] = $sample
    }
    $compared = 0
    foreach ($sample in $Second.metrics.camera_samples) {
        $firstSample = $byTick[[long]$sample.tick]
        if (!$firstSample) { continue }
        for ($axis = 0; $axis -lt 3; ++$axis) {
            if ([Math]::Abs($sample.position_m[$axis] - $firstSample.position_m[$axis]) -gt 0.0001) {
                throw "Camera position differs at fixed tick $($sample.tick)"
            }
        }
        for ($row = 0; $row -lt 4; ++$row) {
            for ($column = 0; $column -lt 4; ++$column) {
                if ([Math]::Abs($sample.view_projection[$row][$column] - $firstSample.view_projection[$row][$column]) -gt 0.0001) {
                    throw "Camera view differs at fixed tick $($sample.tick)"
                }
            }
        }
        ++$compared
    }
    if ($compared -lt [Math]::Min(30, $MeasureSeconds)) {
        throw 'Too few shared camera samples for the paired benchmark'
    }
    $compared
}

$prepared = Get-Content -LiteralPath $projectsFile -Raw | ConvertFrom-Json
$cameras = @('first_person', 'third_person', 'top_down')
$cases = @{}
foreach ($item in $prepared.cases) { $cases.Add($item.preset, $item) }
if ($cases.Count -ne 6) { throw 'Expected exactly six prepared action profiles' }
$os = Get-CimInstance Win32_OperatingSystem
$qualifying = $Repeats -ge 3 -and $WarmupSeconds -ge 10 -and $MeasureSeconds -ge 60 -and $SoakSeconds -ge 600
$report = [ordered]@{
    schema_version = 1
    ticket = 'MACH-76'
    test = 'T-M2-11'
    status = 'running'
    started_utc = [DateTimeOffset]::UtcNow.ToString('o')
    configuration = [ordered]@{
        width = 1920
        height = 1080
        vsync = $false
        build = 'development'
        warmup_seconds = $WarmupSeconds
        measurement_seconds = $MeasureSeconds
        repetitions = $Repeats
        soak_seconds = $SoakSeconds
    }
    environment = [ordered]@{
        os = $os.Caption
        os_version = $os.Version
        os_build = $os.BuildNumber
        cpu = @(Get-CimInstance Win32_Processor | Select-Object Name, NumberOfCores, NumberOfLogicalProcessors)
        graphics = @(Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion)
    }
    prepared_artifacts_sha256 = Get-Digest $projectsFile
    runs = [Collections.Generic.List[object]]::new()
    comparisons = [Collections.Generic.List[object]]::new()
}
Write-Host "Render evidence: $reportFile"
Save-Report

try {
    $report.asset_cook = Measure-AssetCook $cases['action.first_person.pbr']
    for ($repeat = 1; $repeat -le $Repeats; ++$repeat) {
        $styles = if ($repeat % 2) { @('pbr', 'toon') } else { @('toon', 'pbr') }
        for ($index = 0; $index -lt $cameras.Count; ++$index) {
            $camera = $cameras[($index + $repeat - 1) % $cameras.Count]
            $pair = @{}
            foreach ($style in $styles) {
                $presetName = "action.$camera.$style"
                $measured = Measure-Preset $cases[$presetName] $repeat $WarmupSeconds $MeasureSeconds
                $report.runs.Add($measured)
                $pair[$style] = $measured
                Save-Report
            }
            $report.comparisons.Add(@{
                camera = $camera
                repeat = $repeat
                matching_fixed_ticks = Compare-CameraPath $pair.pbr $pair.toon
                pbr_gpu_p95_ms = $pair.pbr.metrics.gpu_frame_p95_ms
                toon_gpu_p95_ms = $pair.toon.metrics.gpu_frame_p95_ms
                pbr_gpu_p95_relative_to_toon = $pair.pbr.metrics.gpu_frame_p95_ms / $pair.toon.metrics.gpu_frame_p95_ms
            })
            Save-Report
        }
    }
    $report.soak = Measure-Preset $cases['action.third_person.toon'] 0 0 $SoakSeconds -Debug
    $report.status = if ($qualifying) { 'passed' } else { 'smoke_passed' }
} catch {
    $report.status = 'failed'
    $report.error = $_.ToString()
    throw
} finally {
    $report.ended_utc = [DateTimeOffset]::UtcNow.ToString('o')
    Save-Report
}

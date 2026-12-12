#Requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Compatibility,
    [Parameter(Mandatory)][string]$RenderMetrics,
    [Parameter(Mandatory)][string]$DemoDirectory,
    [Parameter(Mandatory)][string]$Package,
    [Parameter(Mandatory)][string]$Archive,
    [Parameter(Mandatory)][string]$ArchiveProvenance,
    [Parameter(Mandatory)][string]$LocalValidation,
    [Parameter(Mandatory)][string]$SeparateWindowsValidation,
    [Parameter(Mandatory)][string]$SeparateWindowsReceipt,
    [Parameter(Mandatory)][string]$Output
)

$ErrorActionPreference = 'Stop'
$checks = [Collections.Generic.List[object]]::new()
$proof = [ordered]@{}

function Read-Json([string]$FilePath) {
    Get-Content -LiteralPath $FilePath -Raw | ConvertFrom-Json -AsHashtable -Depth 100
}

function Digest([string]$FilePath) {
    (Get-FileHash -LiteralPath $FilePath -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Require([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}

function Check([string]$Id, [scriptblock]$Verify) {
    try {
        & $Verify
        $checks.Add(@{id = $Id; status = 'passed'})
    } catch {
        $checks.Add(@{id = $Id; status = 'blocked'; diagnostic = $_.Exception.Message})
    }
}

Check compatibility {
    $report = Read-Json $Compatibility
    $expected = @((1..6 | ForEach-Object { 'P2-C{0:d2}' -f $_ }) + @(1..13 | ForEach-Object { 'P2-N{0:d2}' -f $_ }))
    Require ($report.status -eq 'passed' -and @($report.cases).Count -eq 19) 'Missing expected compatibility results'
    Require (!(Compare-Object ($expected | Sort-Object) ($report.cases.id | Sort-Object))) 'Unexpected compatibility case set'
    Require (!($report.cases | Where-Object status -ne 'passed')) 'A compatibility case did not pass'
    $cycles = $report.cases | Where-Object id -eq 'P2-N12'
    Require ($cycles.transitions -eq 20) 'Expected 20 profile changes and live restarts'
    $proof.compatibility = @{sha256 = Digest $Compatibility; source_revision = $report.source_revision; cases = 19}
}

Check render_metrics {
    $report = Read-Json $RenderMetrics
    Require ($report.status -eq 'passed' -and @($report.runs).Count -eq 18 -and @($report.comparisons).Count -eq 9) 'Missing qualifying 1080p measurements'
    foreach ($case in $report.runs) {
        $m = $case.metrics
        Require ($m.width -eq 1920 -and $m.height -eq 1080 -and $m.vsync -eq $false -and
            $m.actual_warmup_seconds -ge 10 -and $m.actual_benchmark_seconds -ge 60 -and
            $m.cpu_samples -gt 0 -and $m.cpu_samples -eq $m.gpu_samples -and $m.local_memory_peak_bytes -gt 0 -and
            $m.shader_compile_ms -gt 0 -and $m.startup_ms -gt 0 -and $case.gpu_errors -eq 0) "Incomplete measurement for $($case.preset)"
    }
    $presets = @($report.runs | Group-Object preset)
    Require ($presets.Count -eq 6 -and !($presets | Where-Object Count -ne 3)) 'Expected three measurements for each of six presets'
    Require (!($report.comparisons | Where-Object matching_fixed_ticks -lt 30)) 'Missing paired camera path evidence'
    $soak = $report.soak
    Require ($soak.metrics.actual_benchmark_seconds -ge 600 -and $soak.gpu_debug -eq $true -and
        $soak.gpu_errors -eq 0 -and $soak.metrics.gpu_samples -gt 0) 'Missing error-free 10-minute DX12 run'
    $proof.render_metrics = @{sha256 = Digest $RenderMetrics; runs = 18; soak_seconds = $soak.metrics.actual_benchmark_seconds}
}

Check development_demo {
    $create = Read-Json (Join-Path $DemoDirectory '01-create.json')
    $damage = Read-Json (Join-Path $DemoDirectory '06-apply-damage.json')
    $plan = Read-Json (Join-Path $DemoDirectory '07-style.plan.json')
    $style = Read-Json (Join-Path $DemoDirectory '08-apply-style.json')
    $toon = (Read-Json (Join-Path $DemoDirectory '04-run-toon.json')).result
    $pbr = (Read-Json (Join-Path $DemoDirectory '09-run-pbr.json')).result
    Require ($create.status -eq 'succeeded' -and $create.result.preset.id -eq 'action.top_down.toon' -and
        $damage.project_revision -eq 1 -and $style.project_revision -eq 2 -and
        $plan.target_profile -eq 'action.third_person.pbr' -and $plan.candidate.project_id -eq $create.result.project_id -and
        $plan.candidate.settings.combat.rules.damage -eq 15) 'Missing typed creation, damage edit, or profile transition evidence'
    Require ($toon.render_style.provider -eq 'maha.render.toon' -and $pbr.render_style.provider -eq 'maha.render.pbr' -and
        $toon.capture_tick -eq 2 -and $pbr.capture_tick -eq 2 -and $toon.gpu.errors -eq 0 -and $pbr.gpu.errors -eq 0) 'Missing actual PBR or Toon Player capture'
    $proof.demo = @{
        player_damage = 15
        toon_capture_sha256 = Digest (Join-Path $DemoDirectory 'top-down-toon.bmp')
        pbr_capture_sha256 = Digest (Join-Path $DemoDirectory 'third-person-pbr.bmp')
    }
}

Check separate_windows_package {
    $manifestFile = Join-Path $Package 'package_manifest.json'
    $manifest = Read-Json $manifestFile
    $local = Read-Json $LocalValidation
    $separate = Read-Json $SeparateWindowsValidation
    $receipt = Read-Json $SeparateWindowsReceipt
    $archiveRecord = Read-Json $ArchiveProvenance
    $archiveSha = Digest $Archive
    $manifestSha = Digest $manifestFile
    $exeSha = Digest (Join-Path $Package 'MachEngine.exe')
    $lockSha = Digest (Join-Path $Package 'modules.lock.json')
    $separateProofSha = Digest $SeparateWindowsValidation
    Require ($manifest.profile -eq 'action.third_person.pbr' -and $manifest.build.static_crt -eq $true -and
        $manifest.build.artifact_sha256 -eq $exeSha -and $manifest.build.built_lock_sha256 -eq $lockSha) 'Invalid packaged Player build or lock'
    Require ($archiveRecord.archive_sha256 -eq $archiveSha -and $archiveRecord.executable_sha256 -eq $exeSha -and
        $archiveRecord.built_lock_sha256 -eq $lockSha -and $archiveRecord.package_manifest_sha256 -eq $manifestSha -and
        $archiveRecord.source_revision -match '^[0-9a-f]{40}$' -and
        $archiveRecord.source_revision -eq $manifest.build.source_revision) 'The Windows package does not match its archive build record'
    Require ($receipt.status -eq 'passed' -and $receipt.isolated_workspace -eq $true -and
        $receipt.archive_sha256 -eq $archiveSha -and $receipt.executable_sha256 -eq $exeSha -and
        $receipt.source_revision -eq $archiveRecord.source_revision -and
        $receipt.evidence_sha256 -eq $separateProofSha) 'The isolated Windows playback receipt does not match this archive and report'
    Require ($archiveRecord.workflow_run -match '^\d+$' -and $archiveRecord.workflow_attempt -match '^\d+$' -and
        $receipt.workflow_run -eq $archiveRecord.workflow_run -and $receipt.build_attempt -eq $archiveRecord.workflow_attempt -and
        $receipt.verification_attempt -match '^\d+$' -and [long]$receipt.verification_attempt -ge [long]$receipt.build_attempt -and
        $receipt.build_runner -eq $archiveRecord.build_runner -and
        $receipt.verification_computer_sha256 -eq $separate.environment.computer_name_sha256) 'The isolated Windows receipt does not match the building and verification jobs'
    foreach ($verified in @($local, $separate)) {
        Require ($verified.status -eq 'passed' -and $verified.artifact_sha256 -eq $exeSha -and
            $verified.built_lock_sha256 -eq $lockSha -and $verified.package_manifest_sha256 -eq $manifestSha -and
            $verified.build.source_revision -eq $archiveRecord.source_revision -and
            $verified.gameplay.configured_damage -eq 15 -and
            $verified.gameplay.state.arena.completed[0].enemy_health -eq 0 -and
            $verified.gameplay.state.arena.restarts.Count -eq 1) 'Standalone movement, combat and restart proof does not match the package'
    }
    Require ($local.render.state.gpu.software_adapter -eq $false -and $separate.render.state.gpu.software_adapter -eq $true -and
        $local.environment.computer_name_sha256 -and $separate.environment.computer_name_sha256 -and
        $local.environment.computer_name_sha256 -ne $separate.environment.computer_name_sha256) 'Expected actual hardware and separate Windows software DX12 verification'
    $proof.package = @{
        profile = $manifest.profile
        archive_sha256 = $archiveSha
        artifact_sha256 = $exeSha
        package_manifest_sha256 = $manifestSha
        built_lock_sha256 = $lockSha
        local = $local.environment
        separate_windows = $separate.environment
        source_revision = $archiveRecord.source_revision
        workflow_run = $receipt.workflow_run
        build_attempt = $receipt.build_attempt
        verification_attempt = $receipt.verification_attempt
        separate_proof_sha256 = $separateProofSha
        separate_receipt_sha256 = Digest $SeparateWindowsReceipt
    }
}

$status = if ($checks | Where-Object status -ne 'passed') { 'blocked' } else { 'passed' }
$directory = [IO.Path]::GetFullPath($Output)
[void][IO.Directory]::CreateDirectory($directory)
$result = [ordered]@{schema_version = 1; gate = 'MG2'; status = $status; checks = $checks; evidence = $proof}
[IO.File]::WriteAllText((Join-Path $directory 'MG2.json'), ($result | ConvertTo-Json -Depth 20) + [Environment]::NewLine)
if ($status -ne 'passed') { throw "MG2 remains blocked. See $directory/MG2.json" }
Write-Output "MG2 passed. See $directory/MG2.json"

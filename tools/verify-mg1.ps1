#Requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string] $MahaCli,
    [switch] $LiveCodex
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$sourceRoot = Split-Path -Parent $PSScriptRoot
$cliItem = Get-Item -LiteralPath $MahaCli
if ($cliItem.PSIsContainer -or $cliItem.Extension -ne '.exe') { throw 'Pass the built maha.exe to -MahaCli.' }
$cli = $cliItem.FullName

function Assert-True([bool] $Condition, [string] $Description) {
    if (!$Condition) { throw "MG1 verification failed: $Description" }
}

function Assert-Equal($Actual, $Expected, [string] $Description) {
    Assert-True ($Actual -ceq $Expected) $Description
}

function Assert-Near([double] $Actual, [double] $Expected, [string] $Description) {
    Assert-True ([double]::IsFinite($Actual) -and [Math]::Abs($Actual - $Expected) -le 0.0001) $Description
}

function Read-Json([string] $Path) {
    Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable -Depth 64
}

function Write-Json([string] $Path, $Value) {
    $json = ($Value | ConvertTo-Json -Depth 64) + [Environment]::NewLine
    [IO.File]::WriteAllText($Path, $json)
}

function Get-Sha256([string] $Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Assert-Sha256($Value, [string] $Description) {
    Assert-True ($Value -is [string] -and $Value -cmatch '^[0-9a-f]{64}$') $Description
}

function Out-Path([string] $Path) {
    $absolute = [IO.Path]::GetFullPath($Path, $bundle)
    $relative = [IO.Path]::GetRelativePath($bundle, $absolute)
    Assert-True ($relative -ne '..' -and !$relative.StartsWith('..' + [IO.Path]::DirectorySeparatorChar) -and
        ![IO.Path]::IsPathRooted($relative)) "path is inside the evidence directory ($Path)"
    $absolute
}

function Invoke-Captured([string] $Executable, [string[]] $Arguments, [int] $TimeoutSeconds, [hashtable] $Environment) {
    $start = [Diagnostics.ProcessStartInfo]::new($Executable)
    $start.WorkingDirectory = $sourceRoot
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = [Text.Encoding]::UTF8
    $start.StandardErrorEncoding = [Text.Encoding]::UTF8
    foreach ($argument in $Arguments) { $start.ArgumentList.Add($argument) }
    foreach ($key in $Environment.Keys) { $start.Environment[$key] = $Environment[$key] }
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (!$process.WaitForExit(1000 * $TimeoutSeconds)) {
            try { $process.Kill($true) } catch [InvalidOperationException] {}
            throw "Process exceeded $TimeoutSeconds seconds."
        }
        Assert-True ([Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]] @($stdout, $stderr), 5000)) 'process streams closed'
        @{ exit_code = $process.ExitCode; stdout = $stdout.Result; stderr = $stderr.Result }
    } finally {
        $process.Dispose()
    }
}

function Invoke-Maha(
    [string] $Name, [string[]] $Arguments, [string] $ExpectedCode = '',
    [int] $TimeoutSeconds = 90, [hashtable] $Environment = @{}
) {
    $execution = Invoke-Captured $cli ($Arguments + '--json') $TimeoutSeconds $Environment
    [IO.File]::WriteAllText((Out-Path "$Name.reply.json"), $execution.stdout)
    [IO.File]::WriteAllText((Out-Path "$Name.stderr.log"), $execution.stderr)
    $reply = $execution.stdout | ConvertFrom-Json -AsHashtable -Depth 64
    if ($ExpectedCode) {
        Assert-True ($execution.exit_code -ne 0 -and $reply.status -ceq 'failed' -and
            @($reply.diagnostics | Where-Object code -CEQ $ExpectedCode).Count -gt 0) "$Name returns $ExpectedCode"
    } else {
        $diagnostics = ($reply.diagnostics | ConvertTo-Json -Depth 8 -Compress)
        Assert-True ($execution.exit_code -eq 0 -and $reply.status -ceq 'succeeded') "$Name succeeded ($diagnostics)"
    }
    $reply
}

function Get-SourceHead {
    $rev = Invoke-Captured $git @('rev-parse', '--verify', 'HEAD') 15 @{}
    $status = Invoke-Captured $git @('status', '--porcelain', '--untracked-files=all') 15 @{}
    Assert-True ($rev.exit_code -eq 0 -and $rev.stdout.Trim() -cmatch '^[0-9a-f]{40}$' -and
        $status.exit_code -eq 0 -and !$status.stdout.Trim()) 'run from a clean, committed source checkout'
    $rev.stdout.Trim()
}

function Save-Report {
    $temporary = $reportPath + '.tmp'
    Write-Json $temporary $report
    [IO.File]::Move($temporary, $reportPath, $true)
}

function Start-Check([string] $Name) {
    $script:currentCheck = $Name
    $report.checks[$Name] = 'running'
    Save-Report
}

function Pass-Check {
    $report.checks[$script:currentCheck] = 'passed'
    $script:currentCheck = $null
    Save-Report
}

function Assert-Selected($Run) {
    Assert-Equal ($Run.activation_order -join ',') ($selected -join ',') 'selected activation order'
    Assert-Equal ($Run.registered_modules -join ',') ($selected -join ',') 'exact compiled native registration'
    $active = @($Run.lifecycle | Where-Object event -CEQ 'active' | ForEach-Object module)
    Assert-Equal ($active -join ',') ($selected -join ',') 'actual activation trace'
    Assert-True ($Run.service_invoked -eq $true) 'selected Luau service invoked'
}

function Assert-Identity($Run) {
    foreach ($key in @('build_id', 'engine_build_id', 'source_revision', 'toolchain_lock_hash', 'built_lock_sha256')) {
        Assert-Equal $Run[$key] $build[$key] "run $key matches the Shipping build"
    }
    Assert-True ($Run.source_dirty -is [bool] -and !$Run.source_dirty) 'run reports the clean source'
}

function Assert-Movement($Reply, [int] $Revision, [double] $Speed) {
    $run = $Reply.result
    Assert-Identity $run
    Assert-Selected $run
    Assert-Sha256 $run.api_sha256 'run API hash'
    if ($script:apiHash) { Assert-Equal $run.api_sha256 $script:apiHash 'native API remains identical' }
    Assert-Equal $Reply.project_revision $Revision 'native project revision'
    Assert-Equal $run.state.project_revision $Revision 'state project revision'
    Assert-Equal $run.ticks 60 'completed ticks'
    Assert-Equal $run.state.tick 60 'state tick'
    Assert-Near $run.movement_speed $Speed 'session movement speed'
    $cube = @($run.state.entities | Where-Object id -CEQ '10000000-0000-4000-8000-000000000001')
    Assert-Equal $cube.Count 1 'one cube entity'
    Assert-True ($cube[0].position.Count -eq 3 -and $null -ne $cube[0].position[1]) 'cube reports its Y coordinate'
    Assert-Near $cube[0].position[1] ($Speed - 0.75) 'simulated cube Y'
    [double] $cube[0].position[1]
}

function Capture-Frame([string] $Name, [int] $Revision, [double] $Speed) {
    $capturePath = Out-Path "$Name.bmp"
    $reply = Invoke-Maha $Name @('run', '--project', $project, '--headless', '--ticks', '60', '--gpu-debug', '--capture', $capturePath)
    $y = Assert-Movement $reply $Revision $Speed
    $run = $reply.result
    Assert-Equal $run.capture_tick 60 'GPU capture tick'
    Assert-Equal $run.render_snapshot.tick 60 'render snapshot tick'
    Assert-Equal $run.render_snapshot.project_revision $Revision 'render snapshot revision'
    Assert-Equal $run.render_snapshot.world_epoch $run.state.world_epoch 'state and rendered frame world epoch'
    $draw = @($run.render_snapshot.draws | Where-Object mesh -CEQ 'builtin.cube')
    Assert-Equal $draw.Count 1 'one cube draw'
    Assert-True ($draw[0].world.Count -eq 4 -and $null -ne $draw[0].world[3][1]) 'cube draw has a world matrix'
    Assert-Near $draw[0].world[3][1] $y 'rendered cube Y matches simulation'
    Assert-True ($run.gpu.debug_layer -eq $true -and $run.gpu.submitted_frames -ge 60 -and $run.gpu.errors -eq 0 -and
        ![string]::IsNullOrWhiteSpace($run.gpu.adapter)) '60 submitted DX12 frames with the debug layer and no errors'
    $bytes = [IO.File]::ReadAllBytes($capturePath)
    Assert-True ($bytes.Length -gt 54 -and $bytes[0] -eq 0x42 -and $bytes[1] -eq 0x4D) 'valid BMP capture'
    @{
        frame = "$Name.bmp"; reply = "$Name.reply.json"; capture_sha256 = Get-Sha256 $capturePath
        movement_speed = $Speed; y = $y; tick = 60; revision = $Revision; adapter = $run.gpu.adapter
    }
}

function Assert-Preserved {
    Assert-Equal (Get-Sha256 $projectProfile) $initialProfileHash 'original project profile preserved'
    Assert-Equal (Get-Sha256 $projectLock) $initialLockHash 'original project lock preserved'
    Assert-BuildPreserved
}

function Assert-BuildPreserved {
    Assert-Equal (Get-Sha256 $buildReceipt) $receiptHash 'successful build receipt preserved'
    Assert-Equal (Get-Sha256 $build.artifact) $build.engine_build_id 'successful executable preserved'
    Assert-Equal (Get-Sha256 $build.build_lock) $build.built_lock_sha256 'successful build lock preserved'
}

function Apply-Profile([string] $Name, [string] $Candidate, [int] $BaseRevision) {
    $planned = Invoke-Maha "$Name-plan" @('profile', 'plan', '--project', $project, '--candidate', $Candidate)
    Assert-Equal $planned.result.status 'ready' "$Name plan is ready"
    Assert-Equal $planned.result.base_revision $BaseRevision "$Name plan base revision"
    Assert-Equal $planned.result.base_profile_sha256 (Get-Sha256 $projectProfile) "$Name plan matches active profile"
    $planPath = Out-Path "$Name.plan.json"
    Write-Json $planPath $planned.result
    $applied = Invoke-Maha "$Name-apply" @('change', 'apply', '--project', $project, '--plan', $planPath,
        '--request-id', "mg1-$Name")
    Assert-Equal $applied.project_revision ($BaseRevision + 1) "$Name committed revision"
    Assert-Equal (Get-Sha256 $projectProfile) $planned.result.candidate_profile_sha256 "$Name committed profile"
}

$evidenceBase = $sourceRoot
foreach ($segment in @('out', 'mg1', [guid]::NewGuid().ToString('N'))) {
    $evidenceBase = Join-Path $evidenceBase $segment
    $directory = [IO.Directory]::CreateDirectory($evidenceBase)
    Assert-True (!$directory.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) "ordinary evidence directory ($segment)"
}
$bundle = $evidenceBase
$reportPath = Out-Path 'reports/MG1.json'
[void][IO.Directory]::CreateDirectory((Split-Path -Parent $reportPath))
$report = [ordered]@{
    schema_version = 1
    gate = 'MG1'
    status = 'blocked'
    live_codex_requested = [bool] $LiveCodex
    checks = [ordered]@{
        clean_source = 'not_run'; shipping_build = 'not_run'; baseline_gpu_capture = 'not_run'
        standalone_package = 'not_run'; invalid_candidate_preserved = 'not_run'
        damaged_scene_preserved = 'not_run'; failed_build_preserved = 'not_run'
        native_rollback = 'not_run'; live_codex = 'not_run'; final_integrity = 'not_run'
    }
    identity = [ordered]@{}
    artifacts = [ordered]@{}
}
$script:currentCheck = $null
$script:apiHash = $null
Save-Report
Write-Host "MG1 evidence report: $reportPath"

try {
    Start-Check 'clean_source'
    $git = (Get-Command git.exe -CommandType Application).Source
    $head = Get-SourceHead
    $report.identity.source_revision = $head
    Pass-Check

    Start-Check 'shipping_build'
    $project = Out-Path 'project'
    $projectProfile = Join-Path $project 'project.maha.json'
    $projectLock = Join-Path $project 'modules.lock.json'
    $scenePath = Join-Path $project 'primitive.scene.json'
    $buildReceipt = Join-Path $project '.maha/build.json'
    $created = Invoke-Maha 'project-create' @('project', 'create', $project, '--preset', 'foundation.primitive')
    Assert-Equal $created.project_revision 0 'pristine project revision'
    [void](Invoke-Maha 'module-resolve' @('modules', 'resolve', '--project', $project))
    $sceneFixture = Join-Path $sourceRoot 'tests/fixtures/foundation/primitive.scene.json'
    [IO.File]::Copy($sceneFixture, $scenePath)
    $originalScene = [IO.File]::ReadAllBytes($scenePath)
    $originalProfile = [IO.File]::ReadAllBytes($projectProfile)
    $initialProfileHash = Get-Sha256 $projectProfile
    $initialLockHash = Get-Sha256 $projectLock
    $initialLock = Read-Json $projectLock
    $build = (Invoke-Maha 'shipping-build' @('build', '--project', $project, '--configuration', 'shipping') -TimeoutSeconds 900).result
    Assert-Equal $build.configuration 'shipping' 'Shipping configuration'
    Assert-Equal $build.revision 0 'original Shipping build revision'
    Assert-Equal $build.source_revision $head 'Shipping build source commit'
    Assert-True ($build.source_dirty -is [bool] -and !$build.source_dirty -and $build.static_crt -eq $true) 'clean source and static CRT'
    Assert-True (![string]::IsNullOrWhiteSpace($build.build_id)) 'Shipping build ID'
    Assert-Sha256 $build.engine_build_id 'Shipping engine binary hash'
    Assert-Equal (Get-Sha256 $build.artifact) $build.engine_build_id 'Shipping engine artifact'
    Assert-Equal $build.artifact_sha256 $build.engine_build_id 'recorded artifact hash'
    Assert-Equal (Get-Sha256 (Join-Path $sourceRoot 'toolchain.lock.json')) $build.toolchain_lock_hash 'locked toolchain file'
    Assert-Equal (Get-Sha256 $build.build_lock) $build.built_lock_sha256 'built lock file'
    $builtLock = Read-Json $build.build_lock
    $selected = @($builtLock.activation_order)
    $expected = 'maha.assets,maha.render.core,maha.render.dx12,maha.script.luau,maha.world'
    Assert-Equal (($selected | Sort-Object) -join ',') $expected 'exact primitive module closure'
    Assert-Equal $builtLock.status 'built' 'built lock status'
    Assert-Equal $builtLock.engine_build_id $build.engine_build_id 'built lock engine hash'
    Assert-Equal $builtLock.toolchain_lock_hash $build.toolchain_lock_hash 'built lock toolchain hash'
    $receiptHash = Get-Sha256 $buildReceipt
    Assert-Preserved
    foreach ($key in @('build_id', 'engine_build_id', 'toolchain_lock_hash', 'built_lock_sha256')) {
        $report.identity[$key] = $build[$key]
    }
    [IO.File]::Copy($build.build_lock, (Out-Path 'built.lock.json'))
    [IO.File]::Copy($build.configure_log, (Out-Path 'shipping-configure.log'))
    [IO.File]::Copy($build.build_log, (Out-Path 'shipping-compile.log'))
    $report.artifacts.shipping_build = 'shipping-build.reply.json'
    $report.artifacts.built_lock = 'built.lock.json'
    Pass-Check

    Start-Check 'baseline_gpu_capture'
    $report.artifacts.baseline = Capture-Frame 'baseline-60' 0 1
    $baseline = (Read-Json (Out-Path 'baseline-60.reply.json')).result
    $script:apiHash = $baseline.api_sha256
    $api = Read-Json $baseline.api_files.metadata
    Assert-Equal ($api | ConvertTo-Json -Depth 64 -Compress) ($baseline.api | ConvertTo-Json -Depth 64 -Compress) 'persisted API metadata matches the run'
    Assert-Equal $api.sha256 $script:apiHash 'persisted API identity'
    Assert-Equal (($api.functions.name | Sort-Object) -join ',') 'after,entity,move,position,spawn' 'exact canonical API functions'
    $types = [IO.File]::ReadAllText($baseline.api_files.types)
    foreach ($function in $api.functions) {
        Assert-True ($function.status -ceq 'implemented' -and $function.provider -cin $selected -and
            $types.Contains($function.name + ':')) "native binding and declaration for $($function.name)"
    }
    [IO.File]::Copy($baseline.api_files.metadata, (Out-Path 'player-api.json'))
    [IO.File]::Copy($baseline.api_files.types, (Out-Path 'player-api.d.luau'))
    $report.identity.api_sha256 = $script:apiHash
    $report.identity.activation_order = $selected
    $report.artifacts.api_metadata = 'player-api.json'
    $report.artifacts.api_types = 'player-api.d.luau'
    Pass-Check

    Start-Check 'standalone_package'
    & (Join-Path $sourceRoot 'tests/shipping-package.ps1') -MahaCli $cli -Project $project -EvidenceDirectory $bundle
    $shipping = Read-Json (Out-Path 'shipping-evidence.json')
    Assert-Equal $shipping.status 'passed' 'standalone package evidence status'
    foreach ($key in @('build_id', 'engine_build_id', 'source_revision', 'toolchain_lock_hash', 'built_lock_sha256', 'api_sha256')) {
        Assert-Equal $shipping[$key] $report.identity[$key] "standalone package $key"
    }
    Assert-Equal ($shipping.activation_order -join ',') ($selected -join ',') 'packaged activation order'
    foreach ($key in @('standalone_default_window', 'standalone_without_dev_tools', 'missing_dependency',
        'damaged_package_scene', 'existing_package_preserved', 'static_imports', 'package_gpu_capture')) {
        Assert-Equal $shipping.checks[$key] 'passed' "standalone package $key"
    }
    Assert-Equal $shipping.checks.startup_shutdown_cycles 20 '20 standalone startup and shutdown cycles'
    foreach ($artifact in $shipping.artifacts.Values) {
        Assert-True (Test-Path -LiteralPath (Out-Path $artifact)) "standalone artifact exists ($artifact)"
    }
    $report.artifacts.standalone = 'shipping-evidence.json'
    Pass-Check

    Start-Check 'invalid_candidate_preserved'
    $invalidCandidate = Out-Path 'invalid-candidate.json'
    $invalid = Read-Json $projectProfile
    $invalid.settings.movement_speed = -1
    Write-Json $invalidCandidate $invalid
    [void](Invoke-Maha 'invalid-candidate-run' @('run', '--project', $project, '--headless', '--ticks', '60',
        '--candidate', $invalidCandidate) -ExpectedCode 'E_SETTINGS')
    Assert-Preserved
    $report.artifacts.invalid_candidate = 'invalid-candidate-run.reply.json'
    Pass-Check

    Start-Check 'damaged_scene_preserved'
    $damaged = Read-Json $scenePath
    $damaged.entities[0].components.mesh_renderer.asset_id = 'builtin.missing'
    try {
        Write-Json $scenePath $damaged
        [void](Invoke-Maha 'damaged-project-run' @('run', '--project', $project, '--headless', '--ticks', '60') -ExpectedCode 'E_SCENE_ASSET')
        [void](Invoke-Maha 'damaged-project-build' @('build', '--project', $project, '--configuration', 'shipping') -ExpectedCode 'E_SCENE_ASSET')
        Assert-Preserved
    } finally {
        [IO.File]::WriteAllBytes($scenePath, $originalScene)
    }
    [void](Assert-Movement (Invoke-Maha 'restored-scene-run' @('run', '--project', $project, '--headless', '--ticks', '60')) 0 1)
    $report.artifacts.damaged_scene = @('damaged-project-run.reply.json', 'damaged-project-build.reply.json', 'restored-scene-run.reply.json')
    Pass-Check

    Start-Check 'failed_build_preserved'
    [void](Invoke-Maha 'failed-configure' @('build', '--project', $project, '--configuration', 'shipping') -ExpectedCode 'E_PROCESS' -Environment @{
        CMAKE_GENERATOR = 'MachEngine-MG1-InvalidGenerator'
    })
    Assert-Preserved
    [void](Assert-Movement (Invoke-Maha 'previous-build-run' @('run', '--project', $project, '--headless', '--ticks', '60')) 0 1)
    $report.artifacts.failed_build = @('failed-configure.reply.json', 'previous-build-run.reply.json')
    Pass-Check

    Start-Check 'native_rollback'
    $rollbackCandidate = Out-Path 'original-profile.json'
    [IO.File]::WriteAllBytes($rollbackCandidate, $originalProfile)
    $validCandidate = Out-Path 'rollback-preview-profile.json'
    $valid = Read-Json $projectProfile
    $valid.settings.movement_speed = 1.5
    Write-Json $validCandidate $valid
    $preview = Invoke-Maha 'rollback-preview' @('run', '--project', $project, '--headless', '--ticks', '60', '--candidate', $validCandidate)
    [void](Assert-Movement $preview 0 1.5)
    Assert-Preserved
    Apply-Profile 'rollback-fixture' $validCandidate 0
    try {
        Write-Json $scenePath $damaged
        [void](Invoke-Maha 'restart-failed' @('run', '--project', $project, '--headless', '--ticks', '60') -ExpectedCode 'E_SCENE_ASSET')
    } finally {
        [IO.File]::WriteAllBytes($scenePath, $originalScene)
        Apply-Profile 'rollback-restore' $rollbackCandidate 1
    }
    Assert-Preserved
    $restored = Invoke-Maha 'rollback-verified' @('run', '--project', $project, '--headless', '--ticks', '60')
    [void](Assert-Movement $restored 2 1)
    $report.artifacts.rollback = @('rollback-preview.reply.json', 'rollback-fixture-apply.reply.json', 'restart-failed.reply.json',
        'rollback-restore-apply.reply.json', 'rollback-verified.reply.json')
    Pass-Check

    if ($LiveCodex) {
        Start-Check 'live_codex'
        $before = Capture-Frame 'codex-before-60' 2 1
        $requestId = 'mg1-doubled-movement'
        $prompt = 'Double the movement speed of the primitive cube by applying a multiplier of exactly 2.'
        $ask = Invoke-Maha 'codex-ask' @('ask', $prompt, '--project', $project, '--request-id', $requestId) -TimeoutSeconds 540
        Assert-Equal $ask.project_revision 3 'real request applied once'
        Assert-Equal $ask.result.status 'succeeded' 'real request succeeded'
        Assert-Equal $ask.result.revision 3 'real request result revision'
        $provider = $ask.result.provider
        Assert-Equal $provider.provider 'codex' 'Codex provider'
        Assert-Equal $provider.auth 'chatgpt' 'ChatGPT authentication'
        Assert-Equal $provider.attempts 1 'one real Codex proposal attempt'
        $requestHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($requestId))).ToLowerInvariant()
        Assert-Equal $provider.task_id $requestHash 'provider evidence is tied to this request'
        Assert-True (($provider.thread_id -is [string]) -and ($provider.thread_id -cmatch '^[a-zA-Z0-9_-]+$') -and
            ![string]::IsNullOrWhiteSpace($provider.model) -and $provider.elapsed_ms -ge 0 -and
            $provider.usage.input_tokens -gt 0 -and $provider.usage.output_tokens -gt 0) 'real provider thread, model, and token usage'
        $difference = $ask.result.diff
        Assert-Equal ($difference.Keys -join ',') '/settings/movement_speed' 'real request changed only movement speed'
        Assert-Near $difference['/settings/movement_speed'].before 1 'old movement speed'
        Assert-Near $difference['/settings/movement_speed'].after 2 'new movement speed'
        foreach ($stage in @('before', 'candidate', 'after')) {
            $entry = $ask.result[$stage]
            Assert-Equal $entry.revision $(if ($stage -eq 'after') { 3 } else { 2 }) "$stage project revision"
            Assert-Equal $entry.ticks 60 "$stage matched 60 ticks"
            foreach ($key in @('build_id', 'engine_build_id', 'api_sha256')) {
                Assert-Equal $entry[$key] $report.identity[$key] "$stage $key"
            }
            Assert-True ($entry.position.Count -eq 3 -and $null -ne $entry.position[1]) "$stage position"
            Assert-Near $entry.position[1] $(if ($stage -eq 'before') { 0.25 } else { 1.25 }) "$stage Y position"
        }
        $after = Capture-Frame 'codex-after-60' 3 2
        Assert-Equal $before.adapter $after.adapter 'same DX12 adapter'
        Assert-Near ($after.y + 0.75) (2 * ($before.y + 0.75)) 'measured 60-tick displacement doubled'
        Assert-True ($before.capture_sha256 -cne $after.capture_sha256) 'movement changed the captured frame'
        $expectedProfile = Read-Json $rollbackCandidate
        $expectedProfile.settings.movement_speed = 2
        $actualProfile = Read-Json $projectProfile
        Assert-Equal ($actualProfile | ConvertTo-Json -Depth 64 -Compress) ($expectedProfile | ConvertTo-Json -Depth 64 -Compress) 'actual project changed only movement speed'
        $journal = Out-Path $ask.result.journal
        $expectedJournal = Out-Path (Join-Path $project ".maha/ask/$requestHash/journal.json")
        Assert-True ($journal -ieq $expectedJournal) 'journal path matches this request'
        $journalEvidence = Read-Json $journal
        Assert-Equal $journalEvidence.status 'succeeded' 'durable request journal succeeded'
        Assert-Equal $journalEvidence.provider.thread_id $provider.thread_id 'durable journal ties to the same provider thread'
        [IO.File]::Copy($journal, (Out-Path 'codex-journal.json'))
        $report.artifacts.live = @{
            before = $before; after = $after; journal = 'codex-journal.json'; reply = 'codex-ask.reply.json'
            provider = $provider
        }
        Pass-Check
    } else {
        $report.checks.live_codex = 'skipped'
        Save-Report
    }

    Start-Check 'final_integrity'
    Assert-Equal (Get-SourceHead) $head 'source commit remains consistent'
    Assert-Equal (Get-Sha256 $scenePath) (Get-Sha256 $sceneFixture) 'project scene restored'
    if ($LiveCodex) {
        $validated = Invoke-Maha 'final-project-validation' @('project', 'validate', '--project', $project)
        $activeLock = Read-Json $projectLock
        $activeLockHash = Get-Sha256 $projectLock
        Assert-Equal $validated.project_revision 3 'validation sees the committed movement revision'
        Assert-Equal ($activeLock | ConvertTo-Json -Depth 64 -Compress) `
            ($validated.result | ConvertTo-Json -Depth 64 -Compress) 'active lock matches fresh resolution'
        $revisionState = Read-Json (Join-Path $project '.maha/revision.json')
        $nativeReceipt = $revisionState.requests["maha-ask:$requestHash"].reply
        Assert-Equal $nativeReceipt.revision 3 'native receipt records the committed movement revision'
        Assert-Equal $nativeReceipt.lock_sha256 $activeLockHash 'native receipt seals the active lock bytes'
        Assert-Sha256 $initialLock.input_sha256 'original resolver input hash'
        Assert-Sha256 $activeLock.input_sha256 'new resolver input hash'
        Assert-True ($activeLock.input_sha256 -cne $initialLock.input_sha256) 'resolver input hash reflects the speed change'
        Assert-Equal $builtLock.input_sha256 $initialLock.input_sha256 'Shipping built lock retains the original resolver input hash'
        [void]$activeLock.Remove('input_sha256')
        [void]$initialLock.Remove('input_sha256')
        Assert-Equal ($activeLock | ConvertTo-Json -Depth 64 -Compress) `
            ($initialLock | ConvertTo-Json -Depth 64 -Compress) 'every other lock field is preserved'
        [IO.File]::Copy($projectLock, (Out-Path 'active.lock.json'))
        $report.identity.active_lock_sha256 = $activeLockHash
        $report.artifacts.active_lock = 'active.lock.json'
        $report.artifacts.final_project_validation = 'final-project-validation.reply.json'
    } else {
        Assert-Equal (Get-Sha256 $projectLock) $initialLockHash 'project lock bytes preserved'
    }
    $packagedLock = Out-Path (Join-Path $shipping.artifacts.package 'modules.lock.json')
    Assert-Equal (Get-Sha256 $packagedLock) $build.built_lock_sha256 'standalone package preserves the original built lock'
    Assert-BuildPreserved
    Pass-Check

    if (@($report.checks.Values | Where-Object { $_ -cne 'passed' }).Count -eq 0) {
        $report.status = 'passed'
    }
    Save-Report
    Write-Host "MG1 $($report.status): $reportPath"
} catch {
    if ($script:currentCheck) { $report.checks[$script:currentCheck] = 'failed' }
    $report.error = $_.Exception.Message
    Save-Report
    throw
}

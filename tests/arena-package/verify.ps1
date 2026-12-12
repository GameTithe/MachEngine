#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Package,
    [Parameter(Mandatory)] [string] $Evidence,
    [switch] $SoftwareDx12
)

$ErrorActionPreference = 'Stop'
$packageRoot = (Resolve-Path -LiteralPath $Package).Path
$evidenceRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Evidence)
$relativeEvidence = [IO.Path]::GetRelativePath($packageRoot, $evidenceRoot)
if (-not [IO.Path]::IsPathRooted($relativeEvidence) -and $relativeEvidence -ne '..' -and
    -not $relativeEvidence.StartsWith('..' + [IO.Path]::DirectorySeparatorChar)) {
    throw 'Evidence must be outside the immutable package directory.'
}
if ((Get-Item -LiteralPath $packageRoot -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw 'The unpacked package must be a regular directory.'
}
$null = [IO.Directory]::CreateDirectory($evidenceRoot)
$cwd = Join-Path $evidenceRoot 'isolated-runtime'
$reportPath = Join-Path $evidenceRoot 'package-validation.json'
if ((Test-Path -LiteralPath $cwd) -or (Test-Path -LiteralPath $reportPath)) {
    throw 'Use a fresh evidence directory for each verification.'
}
$null = New-Item -Path $cwd -ItemType Directory

function Read-Json([string] $Path) {
    Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable
}

function Write-Json([string] $Path, $Value) {
    $Value | ConvertTo-Json -Depth 50 | Set-Content -LiteralPath $Path -Encoding utf8NoBOM
}

function Get-Sha256([string] $Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Assert-Equal($Actual, $Expected, [string] $Label) {
    if ($null -eq $Actual -or $Actual -cne $Expected) {
        throw "${Label}: expected '$Expected', got '$Actual'."
    }
}

function Assert-Inventory($Manifest) {
    $entries = @(Get-ChildItem -LiteralPath $packageRoot -Force -Recurse)
    foreach ($entry in $entries) {
        if ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "A package entry is a reparse point: $($entry.Name)"
        }
    }
    $actual = @($entries | Where-Object { -not $_.PSIsContainer } | ForEach-Object {
        [IO.Path]::GetRelativePath($packageRoot, $_.FullName).Replace('\', '/')
    } | Where-Object { $_ -cne 'package_manifest.json' })
    $files = $Manifest.files
    if ($files -isnot [Collections.IDictionary] -or $files.Count -ne $actual.Count) {
        throw 'The package inventory does not match the unpacked files.'
    }
    foreach ($relative in $actual) {
        if ($files.Keys -cnotcontains $relative) { throw "Unlisted package file: $relative" }
        $entry = $files[$relative]
        $file = Get-Item -LiteralPath (Join-Path $packageRoot $relative) -Force
        Assert-Equal $file.Length $entry.bytes "Size of $relative"
        Assert-Equal (Get-Sha256 $file.FullName) $entry.sha256 "SHA-256 of $relative"
    }
}

function Invoke-Player([string] $Label, $Request) {
    $requestPath = Join-Path $evidenceRoot "$Label-request.json"
    $stdoutPath = Join-Path $evidenceRoot "$Label-state.json"
    $stderrPath = Join-Path $evidenceRoot "$Label-stderr.log"
    Write-Json $requestPath $Request

    $start = [Diagnostics.ProcessStartInfo]::new($playerPath)
    $start.WorkingDirectory = $cwd
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = [Text.Encoding]::UTF8
    $start.StandardErrorEncoding = [Text.Encoding]::UTF8
    $start.ArgumentList.Add($lockPath)
    $start.ArgumentList.Add($requestPath)
    $start.Environment.Clear()
    $start.Environment['SystemRoot'] = $env:SystemRoot
    $start.Environment['WINDIR'] = $env:SystemRoot
    $start.Environment['PATH'] = Join-Path $env:SystemRoot 'System32'
    foreach ($name in @('USERPROFILE', 'APPDATA', 'LOCALAPPDATA', 'TEMP', 'TMP')) {
        $start.Environment[$name] = $cwd
    }

    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(120000)) { throw "Timed out waiting for the packaged Player ($Label)." }
        [IO.File]::WriteAllText($stdoutPath, $stdout.GetAwaiter().GetResult())
        [IO.File]::WriteAllText($stderrPath, $stderr.GetAwaiter().GetResult())
        if ($process.ExitCode -ne 0) { throw "Packaged Player $Label failed with exit code $($process.ExitCode). See $stderrPath" }
        $state = Read-Json $stdoutPath
        $order = $lock.activation_order -join ','
        Assert-Equal ($state.activation_order -join ',') $order "$Label activation order"
        Assert-Equal ($state.registered_modules -join ',') $order "$Label compiled modules"
        $active = @($state.lifecycle | Where-Object event -CEQ 'active' | ForEach-Object module)
        Assert-Equal ($active -join ',') $order "$Label active trace"
        Assert-Equal $state.service_invoked $true "$Label service invocation"
        Assert-Equal $state.api_sha256 $build.api_sha256 "$Label API digest"
        Assert-Equal $state.state.project_revision $build.project_revision "$Label project revision"
        Assert-Equal $state.camera.provider 'maha.camera.third_person' "$Label camera"
        Assert-Equal $state.render_style.provider 'maha.render.pbr' "$Label render style"
        Assert-Equal $state.arena.process_id $process.Id "$Label native Player PID"
        return @{
            state = $state
            process_id = $process.Id
            request = (Split-Path -Leaf $requestPath)
            request_sha256 = (Get-Sha256 $requestPath)
            stdout = (Split-Path -Leaf $stdoutPath)
            stdout_sha256 = (Get-Sha256 $stdoutPath)
            stderr = (Split-Path -Leaf $stderrPath)
        }
    } finally {
        if (-not $process.HasExited) {
            $process.Kill($true)
            $null = $process.WaitForExit(5000)
        }
        $process.Dispose()
    }
}

function Get-BitmapEvidence([string] $Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -le 54 -or $bytes[0] -ne 66 -or $bytes[1] -ne 77) { throw 'The Player capture is not a BMP.' }
    $offset = [BitConverter]::ToInt32($bytes, 10)
    $width = [BitConverter]::ToInt32($bytes, 18)
    $height = [Math]::Abs([BitConverter]::ToInt32($bytes, 22))
    if ($width -lt 1 -or $height -lt 1 -or $offset -lt 54 -or
        [BitConverter]::ToUInt16($bytes, 28) -ne 32 -or $offset + 4L * $width * $height -gt $bytes.Length) {
        throw 'The Player capture does not contain a complete 32-bit image.'
    }
    $colors = [Collections.Generic.HashSet[int]]::new()
    for ($y = 0; $y -lt $height; $y += 24) {
        for ($x = 0; $x -lt $width; $x += 24) {
            $index = $offset + 4 * ($width * $y + $x)
            $null = $colors.Add(([int] $bytes[$index] -shl 16) -bor ([int] $bytes[$index + 1] -shl 8) -bor $bytes[$index + 2])
        }
    }
    if ($colors.Count -lt 2) { throw 'The Player returned a uniform capture.' }
    return @{
        path = (Split-Path -Leaf $Path)
        sha256 = (Get-Sha256 $Path)
        width = $width
        height = $height
        sampled_rgb_colors = $colors.Count
    }
}

$manifestPath = Join-Path $packageRoot 'package_manifest.json'
if ((Get-Item -LiteralPath $manifestPath -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw 'The package manifest must be a regular file.'
}
$manifestSha = Get-Sha256 $manifestPath
$manifest = Read-Json $manifestPath
Assert-Equal $manifest.schema_version 1 'Package manifest version'
Assert-Equal $manifest.profile 'action.third_person.pbr' 'P2-C03 package profile'
Assert-Inventory $manifest

$playerPath = Join-Path $packageRoot 'MachEngine.exe'
$lockPath = Join-Path $packageRoot 'modules.lock.json'
$scenePath = Join-Path $packageRoot 'primitive.scene.json'
$sessionPath = Join-Path $packageRoot 'session.json'
$build = Read-Json (Join-Path $packageRoot 'build.json')
$lock = Read-Json $lockPath
$buildJson = ConvertTo-Json -InputObject $build -Depth 50 -Compress
$manifestBuild = ConvertTo-Json -InputObject $manifest.build -Depth 50 -Compress
Assert-Equal $manifestBuild $buildJson 'Manifest build provenance'
Assert-Equal $build.static_crt $true 'Static shipping runtime'
if ($build.source_revision -cnotmatch '^[a-f0-9]{40}$' -or $build.source_dirty -isnot [bool] -or
    $build.build_id -cnotmatch '^[a-f0-9-]{36}$') { throw 'Missing source/build provenance.' }
Assert-Equal (Get-Sha256 $playerPath) $build.artifact_sha256 'Packaged executable digest'
Assert-Equal (Get-Sha256 $lockPath) $build.built_lock_sha256 'Packaged module lock digest'
Assert-Equal (Get-Sha256 $scenePath) $build.scene_sha256 'Packaged scene digest'
Assert-Equal (Get-Sha256 $sessionPath) $build.session_sha256 'Packaged session digest'
Assert-Equal $lock.status 'built' 'Packaged lock status'
Assert-Equal $lock.project_profile $manifest.profile 'Packaged lock profile'
Assert-Equal $build.engine_build_id $build.artifact_sha256 'Engine build ID'
Assert-Equal $lock.engine_build_id $build.engine_build_id 'Packaged lock engine build ID'
Assert-Equal $lock.toolchain_lock_hash $build.toolchain_lock_hash 'Packaged lock toolchain digest'
Assert-Equal ($lock.activation_order -join ',') ($build.activation_order -join ',') 'Build activation order'
Assert-Equal ($lock.activation_order -join ',') ($build.registered_modules -join ',') 'Build registration order'
foreach ($module in $lock.modules) {
    Assert-Equal $module.native_build_id $build.engine_build_id "Native module $($module.id) digest"
}
if ($manifest.asset_ids.Count -lt 1) { throw 'Missing cooked asset identifiers.' }
$payload = @('MachEngine.exe', 'modules.lock.json', 'primitive.scene.json', 'session.json', 'build.json',
    'LICENSE-Luau.txt', 'LICENSE-nlohmann-json.txt', 'LICENSE-Jolt.txt')
foreach ($id in $manifest.asset_ids) {
    if ($id -cnotmatch '^[a-f0-9-]{36}$') { throw 'Invalid cooked asset identifier.' }
    $recordPath = ".maha/assets/records/$id.json"
    $payload += $recordPath
    $record = Read-Json (Join-Path $packageRoot $recordPath)
    Assert-Equal $record.asset_id $id 'Cooked asset ID'
    Assert-Equal $record.status 'ready' "Cooked asset $id state"
    if ($record.key -cnotmatch '^[a-f0-9]{64}$') { throw "Invalid cooked asset key for $id." }
    foreach ($name in @('asset.json', 'textures.rgba')) {
        $payload += ".maha/assets/objects/$($record.key)/$name"
    }
}

$staged = $manifest.native_verification
Assert-Equal $staged.submitted_frames 2 'Staging render frames'
Assert-Equal $staged.errors 0 'Staging render GPU errors'
if ($staged.software_adapter -isnot [bool] -or $staged.shared_scene.visible_mesh_draws -lt 1) {
    throw 'Missing staging GPU evidence.'
}

$session = Read-Json $sessionPath
Assert-Equal $session.scene 'primitive.scene.json' 'Packaged session scene'
Assert-Equal $session.asset_project '.' 'Packaged session asset root'
$configuredDamage = $session.combat.rules.damage
if ($configuredDamage -isnot [long] -or $configuredDamage -le 0) {
    throw 'The packaged combat session must record its authored attack damage.'
}
if ($session.pbr -and $session.pbr.ibl) {
    Assert-Equal $session.pbr.ibl 'lighting/environment.ibl.json' 'Packaged IBL path'
    $payload += $session.pbr.ibl
}
if (Compare-Object @($payload | Sort-Object -CaseSensitive -Unique) @($manifest.files.Keys) -CaseSensitive) {
    throw 'The manifest must contain only the standalone runtime and its cooked asset closure.'
}
$session.scene = $scenePath
$session.asset_project = $packageRoot
$session.headless = $true
foreach ($key in @('software_dx12', 'debug_overlay', 'gpu_debug', 'benchmark_seconds', 'warmup_seconds', 'character_replay')) {
    $session.Remove($key)
}
$session.arena.Remove('replays')
$session.ticks = 2
$capturePath = Join-Path $evidenceRoot 'render-frame.bmp'
$session.capture = $capturePath
if ($SoftwareDx12) { $session.software_dx12 = $true }
$render = Invoke-Player 'render' $session
Assert-Equal $render.state.ticks 2 'Rendered simulation ticks'
Assert-Equal $render.state.capture_tick 2 'Capture tick'
Assert-Equal $render.state.render_snapshot.tick 2 'Render snapshot tick'
Assert-Equal $render.state.gpu.submitted_frames 2 'DX12 submitted frames'
Assert-Equal $render.state.gpu.shared_scene.frames 2 'DX12 scene frames'
Assert-Equal $render.state.gpu.errors 0 'DX12 render errors'
Assert-Equal $render.state.gpu.software_adapter ([bool] $SoftwareDx12) 'DX12 selected adapter class'
if (-not $render.state.gpu.adapter -or $render.state.gpu.shared_scene.visible_mesh_draws -lt 1) {
    throw 'No DX12 scene geometry was drawn.'
}
$render.capture = Get-BitmapEvidence $capturePath

# The P2-C03 tape moves toward the enemy, attacks, and presses R after the real win.
$tape = [Collections.Generic.List[object]]::new()
$tape.Add(@{ tick = 1; key = 'W'; down = $true })
$tape.Add(@{ tick = 17; key = 'W'; down = $false })
for ($tick = 20; $tick -le 320; $tick += 22) {
    $tape.Add(@{ tick = $tick; key = 'LEFT'; down = $true; viewport_uv = @(0.5, 0.5) })
    $tape.Add(@{ tick = $tick + 1; key = 'LEFT'; down = $false; viewport_uv = @(0.5, 0.5) })
}
$tape.Add(@{ tick = 600; key = 'R'; down = $true })
$session.Remove('capture')
$session.Remove('software_dx12')
$session.ticks = 601
$session.arena.replays = ,$tape.ToArray()
$gameplay = Invoke-Player 'gameplay' $session
Assert-Equal $gameplay.state.ticks 601 'Gameplay fixed ticks'
$arena = $gameplay.state.arena
Assert-Equal $arena.starts.Count 2 'Rounds started'
Assert-Equal $arena.completed.Count 1 'Rounds completed'
Assert-Equal $arena.restarts.Count 1 'In-process restarts'
$initial, $reset = $arena.starts
$round = $arena.completed[0]
$restart = $arena.restarts[0]
Assert-Equal $round.round 'Restarting' 'Retired round state'
Assert-Equal $round.enemy_health 0 'Defeated enemy health'
$win = @($round.transitions | Where-Object round -CEQ 'Won')
$restartTransition = @($round.transitions | Where-Object round -CEQ 'Restarting')
if ($win.Count -ne 1 -or $win[0].tick -ge 600 -or $restartTransition.Count -ne 1 -or $restartTransition[0].tick -ne 600) {
    throw 'The real win and restart do not match the fixed input tape.'
}
$enemy = $session.arena.enemy
$player = @($session.combat.actors | Where-Object id -CNE $enemy)
Assert-Equal $player.Count 1 'Packaged player actor'
$events = @($round.combat.events | Where-Object source -CEQ $player[0].id)
$playerHits = @($events | Where-Object { $_.kind -ceq 'hit' -and $_.target -ceq $enemy })
if (-not ($events | Where-Object kind -CEQ 'attack_started') -or
    -not ($playerHits | Where-Object damage -EQ $configuredDamage) -or
    -not ($events | Where-Object { $_.kind -ceq 'death' -and $_.target -ceq $enemy })) {
    throw 'The packaged player did not land a hit with the authored damage and kill the enemy.'
}
$gameplay.configured_damage = $configuredDamage
$gameplay.player_hits = $playerHits
if (($round.player_position -join ',') -ceq ($initial.player_position -join ',')) {
    throw 'The replay did not move the player from spawn.'
}
foreach ($key in @('player_position', 'enemy_position', 'player_health', 'enemy_health', 'timers', 'subscriptions', 'round', 'tick')) {
    Assert-Equal ($reset[$key] -join ',') ($initial[$key] -join ',') "Restart restored $key"
}
Assert-Equal $reset.round 'Playing' 'Restarted round state'
Assert-Equal $reset.tick 0 'Restarted round baseline tick'
Assert-Equal $reset.timers 1 'Restarted round timers'
Assert-Equal $reset.subscriptions 1 'Restarted round subscriptions'
Assert-Equal $restart.previous_epoch $initial.world_epoch 'Retired world epoch'
Assert-Equal $restart.new_epoch $reset.world_epoch 'Restarted world epoch'
Assert-Equal $arena.current.world_epoch $reset.world_epoch 'Current world epoch'
Assert-Equal $arena.current.tick 1 'Current round advanced in the same process'
Assert-Equal $restart.old_handle 'E_STALE_HANDLE' 'Retired handle rejection'
Assert-Equal $restart.old_callback 'E_ARENA_CALLBACK' 'Retired callback rejection'
Assert-Equal $restart.old_timers_remaining 0 'Retired timers'
Assert-Equal $restart.old_subscription_removed $true 'Retired subscription'
if ($initial.world_epoch -eq $reset.world_epoch) { throw 'The restart reused the retired world epoch.' }

Assert-Equal (Get-Sha256 $manifestPath) $manifestSha 'Unchanged package manifest'
Assert-Inventory $manifest
$os = Get-CimInstance Win32_OperatingSystem
$machineHasher = [Security.Cryptography.SHA256]::Create()
try {
    $nameBytes = [Text.Encoding]::UTF8.GetBytes([Environment]::MachineName.ToUpperInvariant())
    $computerNameHash = [BitConverter]::ToString($machineHasher.ComputeHash($nameBytes)).Replace('-', '').ToLowerInvariant()
} finally {
    $machineHasher.Dispose()
}
$report = [ordered]@{
    schema_version = 1
    ticket = 'MACH-77'
    status = 'passed'
    profile = $manifest.profile
    artifact_sha256 = $build.artifact_sha256
    built_lock_sha256 = $build.built_lock_sha256
    package_manifest_sha256 = $manifestSha
    build = $build
    asset_ids = $manifest.asset_ids
    inventory_files = $manifest.files.Count
    native_verification = $staged
    isolated_working_directory = (Split-Path -Leaf $cwd)
    environment = @{
        computer_name_sha256 = $computerNameHash
        os = $os.Caption
        os_version = $os.Version
        os_build = $os.BuildNumber
        architecture = $os.OSArchitecture
    }
    render = $render
    gameplay = $gameplay
}
Write-Json $reportPath $report
Write-Output "Validated the unchanged Windows arena package. Evidence: $reportPath"

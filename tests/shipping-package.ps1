#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $MahaCli,
    [Parameter(Mandatory)] [string] $Project,
    [Parameter(Mandatory)] [string] $EvidenceDirectory
)

$ErrorActionPreference = 'Stop'
$MahaCli = (Resolve-Path -LiteralPath $MahaCli).Path
$Project = (Resolve-Path -LiteralPath $Project).Path
$evidenceRoot = (Resolve-Path -LiteralPath $EvidenceDirectory).Path
$package = Join-Path $evidenceRoot 'standalone player'
$isolation = Join-Path $evidenceRoot 'isolated-runtime'
$reportPath = Join-Path $evidenceRoot 'shipping-evidence.json'
$windowsRoot = (Resolve-Path -LiteralPath $env:SystemRoot).Path
$system32 = Join-Path $windowsRoot 'System32'

function Assert-Equal($Actual, $Expected, [string] $Label) {
    if ($Actual -cne $Expected) {
        throw "${Label}: expected '$Expected', got '$Actual'"
    }
}

function Read-Json([string] $Path) {
    Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable
}

function Write-Json([string] $Path, $Value) {
    $Value | ConvertTo-Json -Depth 30 | Set-Content -LiteralPath $Path -Encoding utf8NoBOM
}

function File-Hash([string] $Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Invoke-Child([string] $Executable, [string[]] $Arguments, [string] $WorkingDirectory,
                      [switch] $Standalone, [switch] $CloseWindow) {
    $start = [System.Diagnostics.ProcessStartInfo]::new($Executable)
    $start.WorkingDirectory = $WorkingDirectory
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    foreach ($argument in $Arguments) {
        $start.ArgumentList.Add($argument)
    }
    if ($Standalone) {
        $start.Environment.Clear()
        $start.Environment['SystemRoot'] = $windowsRoot
        $start.Environment['WINDIR'] = $windowsRoot
        $start.Environment['PATH'] = $system32
        $start.Environment['USERPROFILE'] = $isolation
        $start.Environment['APPDATA'] = $isolation
        $start.Environment['LOCALAPPDATA'] = $isolation
        $start.Environment['TEMP'] = $isolation
        $start.Environment['TMP'] = $isolation
    }

    $process = [System.Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $windowTitle = $null
        if ($CloseWindow) {
            $deadline = [System.Diagnostics.Stopwatch]::StartNew()
            while (-not $process.HasExited -and $deadline.Elapsed.TotalSeconds -lt 20) {
                $process.Refresh()
                if ($process.MainWindowHandle -ne [IntPtr]::Zero) {
                    $windowTitle = $process.MainWindowTitle
                    break
                }
                Start-Sleep -Milliseconds 50
            }
            if ([string]::IsNullOrWhiteSpace($windowTitle)) {
                throw 'The zero-argument standalone Player did not open a visible window.'
            }
            Start-Sleep -Milliseconds 1200
            if ($process.HasExited -or -not $process.CloseMainWindow()) {
                throw 'The default Player window could not be closed normally.'
            }
        }
        if (-not $process.WaitForExit(60000)) {
            throw "Timed out waiting for $Executable"
        }
        return @{
            exit_code = $process.ExitCode
            stdout = $stdout.GetAwaiter().GetResult()
            stderr = $stderr.GetAwaiter().GetResult()
            window_title = $windowTitle
        }
    } finally {
        if (-not $process.HasExited) {
            $process.Kill()
            $null = $process.WaitForExit(5000)
        }
        $process.Dispose()
    }
}

function Find-Dumpbin {
    $command = Get-Command dumpbin.exe -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($command) {
        return $command.Source
    }
    $vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $visualStudio = & $vswhere -latest -products '*' -requires 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' -property installationPath
        if ($LASTEXITCODE -eq 0 -and $visualStudio) {
            $toolsets = Get-ChildItem -LiteralPath (Join-Path $visualStudio 'VC/Tools/MSVC') -Directory |
                Sort-Object Name -Descending
            foreach ($toolset in $toolsets) {
                $path = Join-Path $toolset.FullName 'bin/Hostx64/x64/dumpbin.exe'
                if (Test-Path -LiteralPath $path -PathType Leaf) {
                    return $path
                }
            }
        }
    }
    throw 'The Visual Studio x64 dumpbin tool is required to inspect shipping imports.'
}

function Read-PlayerResult($Execution, [string] $Label) {
    if ($Execution.exit_code -ne 0) {
        throw "$Label failed with exit code $($Execution.exit_code): $($Execution.stderr)"
    }
    $state = $Execution.stdout | ConvertFrom-Json -AsHashtable
    Assert-Equal ($state.activation_order -join ',') $moduleOrder "$Label activation order"
    Assert-Equal ($state.registered_modules -join ',') $moduleOrder "$Label compiled registration order"
    $active = $state.lifecycle | Where-Object event -CEQ 'active' | ForEach-Object module
    Assert-Equal ($active -join ',') $moduleOrder "$Label active module trace"
    Assert-Equal $state.api_sha256 $provenance.api_sha256 "$Label API hash"
    if (-not $state.service_invoked -or $state.gpu.errors -ne 0 -or $state.gpu.submitted_frames -lt 1) {
        throw "$Label did not run the selected module services and draw without GPU errors."
    }
    return $state
}

function Require-CapturedMovement($Result, [string] $Label) {
    Assert-Equal $Result.ticks 60 "$Label ticks"
    Assert-Equal $Result.state.tick 60 "$Label state tick"
    Assert-Equal $Result.state.project_revision 0 "$Label project revision"
    Assert-Equal $Result.capture_tick 60 "$Label capture tick"
    Assert-Equal $Result.render_snapshot.tick 60 "$Label render snapshot tick"
    $cube = @($Result.state.entities | Where-Object id -CEQ '10000000-0000-4000-8000-000000000001')
    $draw = @($Result.render_snapshot.draws | Where-Object mesh -CEQ 'builtin.cube')
    if ($cube.Count -ne 1 -or $draw.Count -ne 1 -or
        [Math]::Abs($cube[0].position[1] - 0.25) -gt 0.0001 -or
        [Math]::Abs($draw[0].world[3][1] - 0.25) -gt 0.0001 -or
        $Result.gpu.submitted_frames -lt 60) {
        throw "$Label did not produce the expected cube movement and rendered frames."
    }
}

foreach ($path in $package, $isolation, $reportPath) {
    if (Test-Path -LiteralPath $path) {
        throw "The shipping evidence directory already contains $path"
    }
}
$receiptPath = Join-Path $Project '.maha/build.json'
$receipt = Read-Json $receiptPath
$receiptHash = File-Hash $receiptPath
Assert-Equal $receipt.configuration 'shipping' 'build configuration'
Assert-Equal $receipt.revision 0 'baseline build project revision'
if ($receipt.source_revision -cnotmatch '^[0-9a-f]{40}$' -or $receipt.source_dirty -cne $false) {
    throw 'Shipping evidence requires a build of a clean source revision.'
}

$packageArgs = @('package', '--project', $Project, '--output', $package)
$published = Invoke-Child $MahaCli $packageArgs $evidenceRoot
$packageReply = $published.stdout | ConvertFrom-Json -AsHashtable
Assert-Equal $published.exit_code 0 "package exit code ($($published.stderr))"
Assert-Equal $packageReply.status 'succeeded' 'package reply'
$expectedFiles = @('MachEngine.exe', 'modules.lock.json', 'primitive.scene.json', 'session.json', 'build.json',
                   'LICENSE-Luau.txt', 'LICENSE-nlohmann-json.txt')
$sealed = @{}
foreach ($name in $expectedFiles) {
    $file = Get-Item -LiteralPath (Join-Path $package $name)
    if ($file.PSIsContainer -or $file.Length -eq 0) {
        throw "Invalid standalone package file: $name"
    }
    $sealed[$name] = File-Hash $file.FullName
}
Assert-Equal (@(Get-ChildItem -LiteralPath $package -Force).Count) $expectedFiles.Count 'package payload count'

$provenance = Read-Json (Join-Path $package 'build.json')
$lock = Read-Json (Join-Path $package 'modules.lock.json')
$session = Read-Json (Join-Path $package 'session.json')
foreach ($key in 'build_id', 'engine_build_id', 'artifact_sha256', 'source_revision', 'toolchain_lock_hash', 'built_lock_sha256') {
    if ([string]::IsNullOrWhiteSpace($receipt[$key])) {
        throw "The original shipping receipt is missing $key"
    }
    Assert-Equal $provenance[$key] $receipt[$key] "package provenance $key"
}
foreach ($key in 'build_id', 'engine_build_id', 'api_sha256', 'source_revision', 'toolchain_lock_hash') {
    Assert-Equal $packageReply.result[$key] $provenance[$key] "package result $key"
}
Assert-Equal $provenance.source_dirty $false 'clean packaged source'
Assert-Equal $provenance.static_crt $true 'static packaged runtime'
Assert-Equal $provenance.build_revision 0 'packaged build revision'
Assert-Equal $provenance.project_revision 0 'packaged project revision'
Assert-Equal $provenance.artifact_sha256 $sealed['MachEngine.exe'] 'packaged executable hash'
Assert-Equal $provenance.built_lock_sha256 $sealed['modules.lock.json'] 'packaged lock hash'
Assert-Equal $provenance.scene_sha256 $sealed['primitive.scene.json'] 'packaged scene hash'
Assert-Equal $provenance.session_sha256 $sealed['session.json'] 'packaged session hash'
Assert-Equal $lock.status 'built' 'packaged lock status'
Assert-Equal $lock.project_profile 'foundation.primitive' 'packaged profile'
Assert-Equal $lock.engine_build_id $provenance.engine_build_id 'locked engine build'
Assert-Equal $lock.toolchain_lock_hash $provenance.toolchain_lock_hash 'locked toolchain'
Assert-Equal (@($lock.activation_order).Count) 5 'selected module count'
Assert-Equal (@($lock.modules).Count) 5 'locked module count'
$moduleOrder = $lock.activation_order -join ','
Assert-Equal ($provenance.activation_order -join ',') $moduleOrder 'recorded activation order'
Assert-Equal ($provenance.registered_modules -join ',') $moduleOrder 'compiled registration order'
if ($provenance.api_sha256 -cnotmatch '^[0-9a-f]{64}$') {
    throw 'The standalone build did not record an API SHA-256.'
}
Assert-Equal $session.scene 'primitive.scene.json' 'package-relative scene'
Assert-Equal $session.headless $false 'default window mode'
Assert-Equal $session.ticks 0 'default session tick limit'
Assert-Equal $session.movement_speed 1 'baseline packaged speed'

$binary = Join-Path $package 'MachEngine.exe'
$dumpbin = Find-Dumpbin
$imports = Invoke-Child $dumpbin @('/nologo', '/dependents', $binary) $evidenceRoot
Assert-Equal $imports.exit_code 0 'dumpbin exit code'
$dlls = @([regex]::Matches($imports.stdout, '(?im)^\s+([a-z0-9_.-]+\.dll)\s*$') |
    ForEach-Object { $_.Groups[1].Value.ToLowerInvariant() } | Sort-Object -Unique)
if ($dlls -notcontains 'd3d12.dll') {
    throw 'The shipping import inspection did not identify its D3D12 system dependency.'
}
foreach ($dll in $dlls) {
    if ($dll -match '^(?:vcruntime|msvcp|msvcr|concrt|vcomp|api-ms-win-crt-)' -or
        ($dll -notmatch '^(?:api|ext)-ms-win-' -and -not (Test-Path -LiteralPath (Join-Path $system32 $dll) -PathType Leaf))) {
        throw "The standalone executable imports a non-system dependency: $dll"
    }
}
Write-Json (Join-Path $evidenceRoot 'pe-imports.json') @{imports = $dlls}

$null = New-Item -ItemType Directory -Path $isolation
$relocated = Join-Path $isolation 'relocated player'
Copy-Item -LiteralPath $package -Destination $relocated -Recurse
$player = Join-Path $relocated 'MachEngine.exe'
$defaultLaunch = Invoke-Child $player @() $isolation -Standalone -CloseWindow
$defaultState = Read-PlayerResult $defaultLaunch 'Default standalone window'
if ($defaultState.ticks -lt 1) {
    throw 'The visible Player did not advance the simulation before closing.'
}
$defaultState.window_title = $defaultLaunch.window_title
Write-Json (Join-Path $evidenceRoot 'default-window.state.json') $defaultState

$capturePath = Join-Path $evidenceRoot 'standalone-60.bmp'
$requestPath = Join-Path $isolation 'verification session.json'
$session.scene = 'relocated player/primitive.scene.json'
$session.headless = $true
$session.ticks = 60
$session.capture = $capturePath
Write-Json $requestPath $session
$runArgs = @((Join-Path $relocated 'modules.lock.json'), $requestPath)
$result = Read-PlayerResult (Invoke-Child $player $runArgs $isolation -Standalone) 'Standalone capture'
Require-CapturedMovement $result 'Standalone capture'
Assert-Equal $result.api.sha256 $provenance.api_sha256 'standalone API metadata hash'
$apiNames = $result.api.functions | ForEach-Object name | Sort-Object
Assert-Equal ($apiNames -join ',') 'after,entity,move,position,spawn' 'standalone API names'
foreach ($apiFunction in $result.api.functions) {
    if ($lock.activation_order -cnotcontains $apiFunction.provider -or $apiFunction.status -cne 'implemented' -or
        -not $result.api_declarations.Contains($apiFunction.name + ':')) {
        throw "Standalone API function $($apiFunction.name) does not match an active provider and Luau declaration."
    }
}
$bmp = [System.IO.File]::ReadAllBytes($capturePath)
if ($bmp.Length -lt 55 -or $bmp[0] -ne 0x42 -or $bmp[1] -ne 0x4d) {
    throw 'The 60-tick standalone capture is missing or is not a BMP.'
}
Write-Json (Join-Path $evidenceRoot 'standalone-60.state.json') $result

$session.capture = Join-Path $isolation 'restart-frame.bmp'
Write-Json $requestPath $session
$cycles = @(foreach ($index in 1..20) {
    $cycle = Read-PlayerResult (Invoke-Child $player $runArgs $isolation -Standalone) "Standalone cycle $index"
    Require-CapturedMovement $cycle "Standalone cycle $index"
    @{cycle = $index; ticks = $cycle.ticks; capture_tick = $cycle.capture_tick
      api_sha256 = $cycle.api_sha256; gpu = $cycle.gpu; y = $cycle.state.entities[0].position[1]; exit_code = 0}
})
Write-Json (Join-Path $evidenceRoot 'restart-cycles.json') @{cycles = $cycles}

$relocatedLock = Join-Path $relocated 'modules.lock.json'
Remove-Item -LiteralPath $relocatedLock
try {
    $missing = Invoke-Child $player @() $isolation -Standalone
    if ($missing.exit_code -eq 0 -or $missing.stderr -notmatch 'modules\.lock\.json') {
        throw 'A standalone Player with its module lock missing did not fail as expected.'
    }
} finally {
    Copy-Item -LiteralPath (Join-Path $package 'modules.lock.json') -Destination $relocatedLock
}

$scenePath = Join-Path $relocated 'primitive.scene.json'
$damaged = Read-Json $scenePath
$damaged.entities[0].components.mesh_renderer.asset_id = 'builtin.missing'
Write-Json $scenePath $damaged
try {
    $damagedRun = Invoke-Child $player @() $isolation -Standalone
    if ($damagedRun.exit_code -eq 0 -or $damagedRun.stderr -notmatch 'Unknown primitive asset') {
        throw 'An invalid asset in the relocated package scene was not diagnosed.'
    }
} finally {
    Copy-Item -LiteralPath (Join-Path $package 'primitive.scene.json') -Destination $scenePath -Force
}
$restored = Read-PlayerResult (Invoke-Child $player $runArgs $isolation -Standalone) 'Restored standalone'
Require-CapturedMovement $restored 'Restored standalone'

$overlap = Invoke-Child $MahaCli $packageArgs $evidenceRoot
$overlapReply = $overlap.stdout | ConvertFrom-Json -AsHashtable
if ($overlap.exit_code -eq 0 -or $overlapReply.status -cne 'failed' -or
    @($overlapReply.diagnostics).code -cnotcontains 'E_PACKAGE_EXISTS') {
    throw 'Replacing the previously published package was not rejected.'
}
foreach ($name in $expectedFiles) {
    Assert-Equal (File-Hash (Join-Path $package $name)) $sealed[$name] "$name after failed package publication"
}
Assert-Equal (File-Hash $receiptPath) $receiptHash 'build receipt after failed package publication'
Write-Json (Join-Path $evidenceRoot 'shipping-failures.json') @{
    missing_dependency = @{exit_code = $missing.exit_code; diagnostic = $missing.stderr.Trim()}
    damaged_scene = @{exit_code = $damagedRun.exit_code; diagnostic = $damagedRun.stderr.Trim()}
    restored = @{ticks = $restored.ticks; api_sha256 = $restored.api_sha256; gpu = $restored.gpu}
    no_replace = @{exit_code = $overlap.exit_code; code = 'E_PACKAGE_EXISTS'}
}

$report = @{
    status = 'passed'
    build_id = $provenance.build_id
    engine_build_id = $provenance.engine_build_id
    source_revision = $provenance.source_revision
    toolchain_lock_hash = $provenance.toolchain_lock_hash
    built_lock_sha256 = $provenance.built_lock_sha256
    api_sha256 = $provenance.api_sha256
    activation_order = $lock.activation_order
    checks = @{
        standalone_default_window = 'passed'; standalone_without_dev_tools = 'passed'
        startup_shutdown_cycles = $cycles.Count; missing_dependency = 'passed'; damaged_package_scene = 'passed'
        existing_package_preserved = 'passed'; static_imports = 'passed'; package_gpu_capture = 'passed'
    }
    artifacts = @{
        package = 'standalone player'; default_window = 'default-window.state.json'
        capture = 'standalone-60.bmp'; state = 'standalone-60.state.json'
        cycles = 'restart-cycles.json'; imports = 'pe-imports.json'; failures = 'shipping-failures.json'
    }
}
Write-Json $reportPath $report
Write-Host "Verified Windows shipping build $($report.build_id): 20 startup/shutdown cycles and a 60-tick GPU capture."

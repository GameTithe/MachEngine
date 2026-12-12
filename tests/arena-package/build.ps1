#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $OutputDirectory,
    [Parameter(Mandatory)] [ValidatePattern('^[0-9a-f]{40}$')] [string] $SourceRevision
)

$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$output = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $output) { throw "Build output already exists: $output" }

$head = (& git -C $source rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0 -or $head -cne $SourceRevision) { throw 'Checkout does not match the requested revision' }
$changes = & git -C $source status --porcelain=v1
if ($LASTEXITCODE -ne 0 -or $changes) { throw 'Package evidence requires a clean source checkout' }

$handoff = Join-Path $output 'handoff'
$evidence = Join-Path $handoff 'build-evidence'
New-Item -ItemType Directory -Path $evidence -Force | Out-Null
$cliBuild = Join-Path $output 'cli'
$project = Join-Path $output 'project'
$package = Join-Path $output 'package'
$archive = Join-Path $handoff 'arena.zip'
$cli = Join-Path $cliBuild 'Debug/maha.exe'

function Write-Json([string] $Path, $Document) {
    $Document | ConvertTo-Json -Depth 100 | Set-Content -LiteralPath $Path -Encoding utf8NoBOM
}

function Sha256([string] $Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Invoke-Maha([string] $Label, [string[]] $Arguments) {
    $log = Join-Path $evidence "$Label.stderr.log"
    $stdout = & $cli @Arguments --json 2> $log
    $exitCode = $LASTEXITCODE
    $response = $stdout -join "`n"
    Set-Content -LiteralPath (Join-Path $evidence "$Label.json") -Value $response -Encoding utf8NoBOM
    if ($exitCode -ne 0) { throw "maha $Label failed ($exitCode). $response" }
    $parsed = ConvertFrom-Json -InputObject $response -AsHashtable
    if ($parsed.status -cne 'succeeded') { throw "maha $Label did not succeed. $response" }
    return $parsed.result
}

Push-Location -LiteralPath $source
try {
    & cmake --preset windows-development -B $cliBuild -G 'Visual Studio 18 2026' 2>&1 |
        Tee-Object -FilePath (Join-Path $evidence 'configure.log')
    if ($LASTEXITCODE -ne 0) { throw 'Development CLI configure failed' }
    & cmake --build $cliBuild --config Debug --target maha 2>&1 |
        Tee-Object -FilePath (Join-Path $evidence 'compile.log')
    if ($LASTEXITCODE -ne 0) { throw 'Development CLI compile failed' }

    $preset = 'action.third_person.pbr'
    $created = Invoke-Maha 'created' @('project', 'create', $project, '--preset', $preset, '--target', 'windows-x64')
    $plan = Invoke-Maha 'planned' @('profile', 'plan', '--project', $project, '--set', 'combat.rules.damage=15')
    if ($plan.base_revision -ne 0 -or $plan.candidate.project_id -cne $created.project_id -or
        $plan.candidate.settings.combat.rules.damage -ne 15) {
        throw 'Damage plan does not describe the created arena project'
    }
    $planFile = Join-Path $evidence 'damage.plan.json'
    Write-Json $planFile $plan
    $applied = Invoke-Maha 'applied' @('change', 'apply', '--project', $project, '--plan', $planFile,
        '--expected-revision', '0', '--request-id', 'mg2-arena-damage-15', '--software-dx12')
    if ($applied.revision -ne 1 -or $applied.player.gpu.software_adapter -ne $true -or
        $applied.player.gpu.submitted_frames -ne 2) {
        throw 'Damage change did not pass the two-frame WARP candidate verification'
    }
    Copy-Item -LiteralPath $applied.player.capture -Destination (Join-Path $evidence 'damage-candidate.bmp')

    $built = Invoke-Maha 'built' @('build', '--project', $project, '--configuration', 'shipping')
    if ($built.revision -ne 1 -or !$built.static_crt -or $built.source_dirty -or $built.source_revision -cne $SourceRevision) {
        throw 'Static-CRT package build does not match the active project and source revision'
    }
    $packaged = Invoke-Maha 'packaged' @('package', '--project', $project, '--output', $package, '--software-dx12')
    $playerHash = Sha256 (Join-Path $package 'MachEngine.exe')
    $manifest = Join-Path $package 'package_manifest.json'
    if ($packaged.build_id -cne $built.build_id -or $playerHash -cne $built.engine_build_id -or
        $packaged.package_manifest_sha256 -cne (Sha256 $manifest)) {
        throw 'Package executable or manifest does not match the verified build'
    }

    Copy-Item -LiteralPath (Join-Path $project 'project.maha.json'), $manifest -Destination $evidence
    Copy-Item -LiteralPath (Join-Path $package 'modules.lock.json') -Destination (Join-Path $evidence 'built.modules.lock.json')
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'verify.ps1') -Destination $handoff
    [IO.Compression.ZipFile]::CreateFromDirectory($package, $archive, [IO.Compression.CompressionLevel]::Optimal, $false)
    $archiveHash = Sha256 $archive
    $machineName = [Text.Encoding]::UTF8.GetBytes([Environment]::MachineName.ToUpperInvariant())
    $machineHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($machineName)).ToLowerInvariant()
    Write-Json (Join-Path $handoff 'transfer.json') @{
        source_revision = $SourceRevision
        profile = $preset
        project_revision = $packaged.project_revision
        archive_sha256 = $archiveHash
        executable_sha256 = $playerHash
        built_lock_sha256 = $built.built_lock_sha256
        package_manifest_sha256 = $packaged.package_manifest_sha256
        build_runner = $env:RUNNER_NAME
        build_computer_sha256 = $machineHash
        workflow_run = $env:GITHUB_RUN_ID
        workflow_attempt = $env:GITHUB_RUN_ATTEMPT
    }
    Write-Host "Packaged $preset at revision $($packaged.project_revision) with archive SHA-256 $archiveHash"
} finally {
    Pop-Location
}

param(
    [string]$Workspace,
    [string]$Project,
    [string]$Pipe,
    [switch]$Web,
    [switch]$ResetLayout,
    [switch]$SoftwareDx12,
    [switch]$NoBrowser,
    [switch]$BuildOnly
)

$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath (Join-Path $PSScriptRoot '..')
$node = (Get-Command node.exe -CommandType Application -ErrorAction SilentlyContinue).Source
$legacy = $Web -or $NoBrowser -or $SoftwareDx12
if (!$node -or ([version](& $node -p process.versions.node)).Major -lt 24) {
    if ($legacy) { throw 'The web editor requires Node.js 24 or newer.' }
    Write-Warning 'Node.js 24 or newer is required for the Codex panel and MCP.'
}

$cmake = (Get-Command cmake.exe -CommandType Application -ErrorAction SilentlyContinue).Source
if (!$cmake) {
    $finder = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $finder) {
        $vs = & $finder -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($vs) { $cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe' }
    }
}
if (!$cmake -or !(Test-Path -LiteralPath $cmake -PathType Leaf)) {
    throw 'Install CMake and the Visual Studio Desktop development with C++ workload.'
}

if (!$env:CMAKE_BUILD_PARALLEL_LEVEL) { $env:CMAKE_BUILD_PARALLEL_LEVEL = '4' }
$env:MSBUILDDISABLENODEREUSE = '1'
& $cmake --preset windows-development
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if ($legacy) {
    & $cmake --build --preset windows-development --target maha
} else {
    & $cmake --build --preset windows-development --config Release --target MachStudio maha
}
if ($LASTEXITCODE -or $BuildOnly) { exit $LASTEXITCODE }

if (!$legacy) {
    $options = @()
    if ($Workspace) { $options += @('--workspace', $Workspace) }
    if ($Project) { $options += @('--project', $Project) }
    if ($Pipe) { $options += @('--pipe', $Pipe) }
    if ($ResetLayout) { $options += '--reset-layout' }
    & './out/build/windows-development/Release/MachStudio.exe' @options
    if (!$?) { exit 1 }
    exit 0
}

$options = @('apps/editor/server.mjs', '--cli', 'out/build/windows-development/Debug/maha.exe')
if ($Workspace) { $options += @('--workspace', $Workspace) }
if ($SoftwareDx12) { $options += '--software-dx12' }
if (!$NoBrowser) { $options += '--open' }
& $node @options
exit $LASTEXITCODE

param(
    [string]$Workspace,
    [switch]$SoftwareDx12,
    [switch]$NoBrowser,
    [switch]$BuildOnly
)

$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath (Join-Path $PSScriptRoot '..')
$node = (Get-Command node.exe -CommandType Application).Source
if (([version](& $node -p process.versions.node)).Major -lt 24) {
    throw 'MachStudio requires Node.js 24 or newer.'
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
& $cmake --build --preset windows-development --target maha
if ($LASTEXITCODE -or $BuildOnly) { exit $LASTEXITCODE }

$options = @('apps/editor/server.mjs', '--cli', 'out/build/windows-development/Debug/maha.exe')
if ($Workspace) { $options += @('--workspace', $Workspace) }
if ($SoftwareDx12) { $options += '--software-dx12' }
if (!$NoBrowser) { $options += '--open' }
& $node @options
exit $LASTEXITCODE

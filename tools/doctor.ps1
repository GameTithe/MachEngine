param(
    [string]$OutputPath = (Join-Path $PSScriptRoot '../reports/doctor.json'),
    [string]$VisualStudioPath,
    [string]$SdkRoot = (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits/10'),
    [string]$CMakePath,
    [string]$NodePath,
    [string]$LuauSource = (Join-Path $PSScriptRoot '../out/deps/luau')
)

$ErrorActionPreference = 'Stop'
$lockFile = Join-Path $PSScriptRoot '../toolchain.lock.json'
$mahaLock = Get-Content -Raw -LiteralPath $lockFile | ConvertFrom-Json
$diagnostics = [Collections.Generic.List[object]]::new()

function Get-ToolPath([string]$commandName) {
    $command = Get-Command $commandName -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($command) { $command.Source }
}

function Get-VersionOutput([string]$path, [string[]]$arguments) {
    if (!$path -or !(Test-Path -LiteralPath $path -PathType Leaf)) { return }
    $ErrorActionPreference = 'Continue'
    $versionOutput = & $path @arguments 2>$null
    if ($LASTEXITCODE -eq 0) { $versionOutput -join ' ' }
}

function New-Evidence([string]$name, [string]$path, [string]$expected, [string]$actual) {
    $status = if (!$actual) { 'missing' } elseif ($actual -cne $expected) { 'mismatch' } else { 'ok' }
    if ($status -ne 'ok') {
        $diagnostics.Add(@{ code = 'E_ENV'; tool = $name; status = $status; path = $path })
    }
    [ordered]@{ path = $path; expected = $expected; actual = $actual; status = $status }
}

if (!$VisualStudioPath) {
    $finder = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $finder -PathType Leaf) {
        $VisualStudioPath = & $finder -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
}
$clPath = ''
$sdkPath = Join-Path $SdkRoot ('Include/' + $mahaLock.windows_sdk.version)
if ($VisualStudioPath) {
    $compilerDir = Join-Path $VisualStudioPath 'VC/Tools/MSVC'
    $compiler = Get-ChildItem -LiteralPath $compilerDir -Directory -ErrorAction SilentlyContinue |
        Sort-Object { [version]$_.Name } -Descending |
        ForEach-Object { Join-Path $_.FullName 'bin/Hostx64/x64/cl.exe' } |
        Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
        Select-Object -First 1
    if ($compiler) { $clPath = $compiler }
    if (!$CMakePath) {
        $bundledCmake = Join-Path $VisualStudioPath 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
        if (Test-Path -LiteralPath $bundledCmake -PathType Leaf) { $CMakePath = $bundledCmake }
    }
}

if (!$CMakePath) { $CMakePath = Get-ToolPath 'cmake.exe' }
if (!$NodePath) { $NodePath = Get-ToolPath 'node.exe' }
$dxcPath = Join-Path $SdkRoot ('bin/' + $mahaLock.windows_sdk.version + '/x64/dxc.exe')
$actualCompiler = if ($clPath) { (Get-Item -LiteralPath $clPath).VersionInfo.FileVersion }
$actualSdk = if (Test-Path -LiteralPath (Join-Path $sdkPath 'um/windows.h') -PathType Leaf) { $mahaLock.windows_sdk.version }
$actualCmake = if ((Get-VersionOutput $CMakePath @('--version')) -match 'cmake version (\S+)') { $Matches[1] }
$actualDxc = if ((Get-VersionOutput $dxcPath @('--version')) -match 'dxcompiler[^;]+?(\d+\.\d+\.\d+\.\d+)') { $Matches[1] }
$actualNode = Get-VersionOutput $NodePath @('--version')
$actualLts = Get-VersionOutput $NodePath @('-p', 'process.release.lts')
$actualLuau = ''
$gitPath = Get-ToolPath 'git.exe'
if ($gitPath -and (Test-Path -LiteralPath (Join-Path $LuauSource '.git'))) {
    $actualLuau = Get-VersionOutput $gitPath @('-C', $LuauSource, 'rev-parse', 'HEAD')
    $sourceChanges = Get-VersionOutput $gitPath @('-C', $LuauSource, 'status', '--porcelain')
    if ($sourceChanges) { $actualLuau += '+dirty' }
}

$tools = [ordered]@{
    msvc = (New-Evidence 'msvc' $clPath $mahaLock.compiler.version $actualCompiler)
    windows_sdk = (New-Evidence 'windows_sdk' $sdkPath $mahaLock.windows_sdk.version $actualSdk)
    cmake = (New-Evidence 'cmake' $CMakePath $mahaLock.cmake.version $actualCmake)
    dxc = (New-Evidence 'dxc' $dxcPath $mahaLock.dxc.version $actualDxc)
    node = (New-Evidence 'node' $NodePath $mahaLock.node.version $actualNode)
    node_lts = (New-Evidence 'node_lts' $NodePath $mahaLock.node.lts $actualLts)
    luau = (New-Evidence 'luau' (Resolve-Path -LiteralPath $LuauSource -ErrorAction SilentlyContinue).Path $mahaLock.luau.revision $actualLuau)
}
if (![Environment]::Is64BitOperatingSystem -or $env:PROCESSOR_ARCHITECTURE -ne 'AMD64') {
    $diagnostics.Add(@{ code = 'E_ENV'; tool = 'architecture'; status = 'mismatch'; actual = $env:PROCESSOR_ARCHITECTURE })
}
$report = [ordered]@{
    schema_version = 1
    target = $mahaLock.target
    status = if ($diagnostics.Count) { 'failed' } else { 'succeeded' }
    lock_sha256 = (Get-FileHash -LiteralPath $lockFile).Hash.ToLowerInvariant()
    tools = $tools
    diagnostics = $diagnostics.ToArray()
}
$resolvedOutput = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($resolvedOutput)) | Out-Null
$reportJson = $report | ConvertTo-Json -Depth 6
[IO.File]::WriteAllText($resolvedOutput, $reportJson + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
$reportJson
if ($diagnostics.Count) { exit 1 }

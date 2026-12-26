#requires -Version 7.4
[CmdletBinding()]
param(
    [string]$Root = $env:MAHA_AETHERFX_ROOT,
    [switch]$RuntimeOnly,
    [switch]$SkipCodex
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$revision = '78d0ff693e31b4416b8ccddc8c3797e6c14a831e'
if (!$Root) { $Root = Join-Path $HOME 'MachAI/AetherFX' }
$Root = [IO.Path]::GetFullPath($Root, $PWD.Path)
$build = Join-Path $Root 'build'
$binary = Join-Path $build 'bin/aetherfx.exe'

function Write-AetherNotices {
    $deps = Join-Path $build '_deps'
    $tiny = Join-Path $deps 'tinyexr-src'
    $header = Get-Content -Raw -Encoding utf8 -LiteralPath "$tiny/tinyexr.h"
    $miniz = Get-Content -Raw -Encoding utf8 -LiteralPath "$tiny/deps/miniz/miniz.c"
    # TinyEXR and miniz also embed license blocks in their source files.
    $openexr = [regex]::Match($header, '(?s)// Copyright \(c\) 2002.*?// End of OpenEXR license').Value
    $piz = [regex]::Match($header, '(?s)// Copyright \(c\) 2004.*?// \(3 clause BSD license\)').Value
    $licenses = [regex]::Matches($miniz, '(?s)/\*.*?\*/').Value |
        Where-Object { $_ -match 'Permission is hereby granted|This is free and unencumbered' } |
        Select-Object -Unique
    if (!$openexr -or !$piz -or !$licenses) { throw 'Missing TinyEXR or miniz license text.' }
    $notices = @(
        "AetherFX $revision"
        Get-Content -Raw -Encoding utf8 -LiteralPath "$Root/LICENSE", "$Root/THIRD_PARTY_NOTICES.md"
        'nlohmann/json'
        Get-Content -Raw -Encoding utf8 -LiteralPath "$deps/nlohmann_json-src/LICENSE.MIT"
        'stb'
        Get-Content -Raw -Encoding utf8 -LiteralPath "$deps/stb-src/LICENSE"
        'TinyEXR'
        Get-Content -Raw -Encoding utf8 -LiteralPath "$tiny/LICENSE", "$tiny/NOTICE"
        $openexr
        $piz
        'miniz'
        $licenses
    )
    $text = ($notices -join [Environment]::NewLine).Replace("`r`n", "`n")
    [IO.File]::WriteAllText("$build/src/capi/LICENSE-AetherFX.txt", $text)
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath
if (!$vs) { throw 'Install Visual Studio C++ x64 tools, Windows SDK and CMake tools.' }
if (!(Test-Path -LiteralPath "$Root/.git")) {
    git clone --no-checkout https://github.com/holokat/AetherFX.git $Root
    git -C $Root checkout --detach $revision
}
if ((git -C $Root rev-parse HEAD) -ne $revision -or (git -C $Root status --porcelain)) {
    throw "Expected unmodified AetherFX $revision in $Root. Use -Root to install separately."
}

# VsDevShell reads the Windows developer prompt in the console encoding. Keep
# profile paths such as a Korean CODEX_HOME intact on UTF-8 PowerShell hosts.
$consoleEncoding = [Console]::OutputEncoding
$codexHome = $env:CODEX_HOME
try {
    [Console]::OutputEncoding = [Text.Encoding]::GetEncoding([Globalization.CultureInfo]::CurrentCulture.TextInfo.OEMCodePage)
    & "$vs/Common7/Tools/Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
} finally {
    [Console]::OutputEncoding = $consoleEncoding
    $env:CODEX_HOME = $codexHome
}

# The JSON-RPC transport supplies UTF-8 paths even on a Korean Windows desktop.
[void][IO.Directory]::CreateDirectory($build)
$manifest = Join-Path $build 'utf8.manifest'
Copy-Item -LiteralPath "$PSScriptRoot/install.manifest" -Destination $manifest
$configure = @(
    '-S', $Root, '-B', $build, '-G', 'Ninja',
    '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded',
    '-DCMAKE_CXX_FLAGS=/utf-8 /EHsc /D_USE_MATH_DEFINES /DNOMINMAX',
    '-DCMAKE_TRY_COMPILE_CONFIGURATION=Release',
    "-DCMAKE_EXE_LINKER_FLAGS=/MANIFESTINPUT:`"$manifest`"",
    '-DAETHER_BUILD_TESTS=OFF', '-DAETHER_BUILD_CLI=ON'
)
cmake @configure
cmake --build $build --target aetherfx aetherfx_c --parallel 8 |
    Where-Object { $_ -notmatch '^(참고: 포함 파일|Note: including file):' }
Write-AetherNotices
& $binary validate "$Root/examples/effects/fire_aoe.json"
if ($RuntimeOnly) { return }

$python = Join-Path $Root '.venv/Scripts/python.exe'
$server = Join-Path $Root '.venv/Scripts/aetherfx-mcp.exe'
if (!(Test-Path -LiteralPath $python)) { uv venv --python 3.12 "$Root/.venv" }
uv pip install --python $python -e "$Root/python[studio]" 'mcp==2.4.1' --only-binary av 'av==19.1.0'
& $python -X utf8 "$PSScriptRoot/install_probe.py" $Root
if ($SkipCodex) { return }

$existing = (codex mcp list --json | ConvertFrom-Json) | Where-Object name -eq aetherfx
if (!$existing) {
    codex mcp add aetherfx --env PYTHONUTF8=1 -- $server --binary $binary
}
$config = codex mcp get aetherfx --json | ConvertFrom-Json
$stdio = $config.transport
if (!$config.enabled -or $stdio.type -ne 'stdio' -or $stdio.command -ne $server -or
    $stdio.args.Count -ne 2 -or $stdio.args[0] -ne '--binary' -or $stdio.args[1] -ne $binary -or
    $stdio.env.PYTHONUTF8 -ne '1') {
    throw 'Different Codex aetherfx MCP registration. Left unchanged. Inspect with codex mcp get aetherfx.'
}
Write-Host "Codex aetherfx MCP ready at $server"

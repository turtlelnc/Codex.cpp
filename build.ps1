param(
    [switch]$Release,
    [switch]$Debug,
    [switch]$Sqlite,
    [switch]$Minimal,
    [switch]$Test,
    [switch]$Clean,
    [switch]$Offline,
    [ValidateRange(1, 2147483647)]
    [int]$Jobs,
    [string]$Msys2Root = $env:MSYS2_ROOT
)

$ErrorActionPreference = 'Stop'

if ($Release -and $Debug) {
    throw 'Choose either -Release or -Debug.'
}
if ($Test -and $Clean) {
    throw 'Choose either -Test or -Clean.'
}
if (-not $Msys2Root) {
    $Msys2Root = 'C:\msys64'
}
$bash = Join-Path $Msys2Root 'usr\bin\bash.exe'
if (-not (Test-Path -LiteralPath $bash -PathType Leaf)) {
    throw "MSYS2 bash was not found at $bash. Set -Msys2Root to your MSYS2 installation."
}

$buildArgs = @()
if ($Release) { $buildArgs += '--release' }
if ($Debug) { $buildArgs += '--debug' }
if ($Sqlite) { $buildArgs += '--sqlite' }
if ($Minimal) { $buildArgs += '--minimal' }
if ($Test) { $buildArgs += '--test' }
if ($Clean) { $buildArgs += '--clean' }
if ($Offline) { $buildArgs += '--offline' }
if ($PSBoundParameters.ContainsKey('Jobs')) { $buildArgs += '--jobs', "$Jobs" }

$environment = @{
    MSYSTEM = 'UCRT64'
    MSYS2_PATH_TYPE = 'inherit'
    CHERE_INVOKING = '1'
}
$savedEnvironment = @{}
Push-Location -LiteralPath $PSScriptRoot
try {
    foreach ($name in $environment.Keys) {
        $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name)
        [Environment]::SetEnvironmentVariable($name, $environment[$name])
    }
    & $bash -lc 'exec ./build.sh "$@"' codex-build @buildArgs
    $result = $LASTEXITCODE
}
finally {
    foreach ($name in $savedEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name])
    }
    Pop-Location
}
exit $result

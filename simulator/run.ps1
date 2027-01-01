param(
    [switch]$BuildOnly
)

$ErrorActionPreference = "Stop"

$simDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $simDir "build"
$cmakeExe = "C:\Espressif\tools\cmake\4.0.3\bin\cmake.exe"
$ninjaExe = "C:\Espressif\tools\ninja\1.12.1\ninja.exe"
$vcvars = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"

if (-not (Test-Path $vcvars)) {
    throw "vcvars64.bat introuvable : $vcvars"
}

$cmd = @"
call "$vcvars" >nul && "$cmakeExe" -S "$simDir" -B "$buildDir" -G Ninja -DCMAKE_MAKE_PROGRAM="$ninjaExe" -DCMAKE_BUILD_TYPE=Release && "$cmakeExe" --build "$buildDir"
"@

cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

if (-not $BuildOnly) {
    & (Join-Path $buildDir "turndisk_sim.exe")
}

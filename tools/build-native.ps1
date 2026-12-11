param(
    [string] $BuildDirectory,
    [string[]] $Targets = @("agy_dna_compiler", "MetaHeadFramework", "runtime_acceptance")
)
$ErrorActionPreference = "Stop"
$projectDir = Split-Path $PSScriptRoot -Parent
if (-not $BuildDirectory) { $BuildDirectory = Join-Path $projectDir "build/native" }
$BuildDirectory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDirectory)
$vswhere = Join-Path ([Environment]::GetFolderPath("ProgramFilesX86")) "Microsoft Visual Studio/Installer/vswhere.exe"
$vsDir = & $vswhere -latest -products "*" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsDir) { throw "Install Visual Studio Build Tools with Desktop development with C++." }
$devShell = Join-Path $vsDir "Common7/Tools/Launch-VsDevShell.ps1"
& $devShell -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
$cmake = Join-Path $vsDir "Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"
$ninja = Join-Path $vsDir "Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe"
$marker = Join-Path $BuildDirectory 'CMakeFiles/metahead-include-tracking-v1'
$migrate = (Test-Path -LiteralPath (Join-Path $BuildDirectory 'build.ninja')) -and !(Test-Path -LiteralPath $marker)
& $cmake -S $projectDir -B $BuildDirectory -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_BUILD_TYPE=Release"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if ($migrate) {
    # An old Ninja database can silently report zero header dependencies as valid.
    & $cmake --build $BuildDirectory --target clean
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
if (!(Test-Path -LiteralPath $marker)) {
    [IO.File]::WriteAllText($marker, 'MSVC include probe enabled.')
}
& $cmake --build $BuildDirectory --target @Targets --parallel 4
exit $LASTEXITCODE

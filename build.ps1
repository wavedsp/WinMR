param(
  [switch]$Test,
  [switch]$NoArm64,
  [string]$OutputDirectory = (Join-Path $PSScriptRoot 'bin')
)
$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'get-dependencies.ps1')
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsInfo = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json | ConvertFrom-Json
if (!$vsInfo) { throw 'Visual Studio C++ desktop build tools are required.' }
$vs = $vsInfo[0].installationPath
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (!(Test-Path $cmake)) { $cmake = (Get-Command cmake -ErrorAction Stop).Source }
# The generator follows the Visual Studio found, e.g. "Visual Studio 17 2022". It is
# taken from CMake's own list by major version: vswhere's catalog.productLineVersion
# is the year for VS 2022 but "18" for VS 2026, so it cannot name the generator.
$vsMajor = ([version]$vsInfo[0].installationVersion).Major
$generator = (& $cmake -E capabilities | ConvertFrom-Json).generators.name |
  Where-Object { $_ -match "^Visual Studio $vsMajor \d{4}$" } | Select-Object -First 1
if (!$generator) { throw "$cmake has no generator for Visual Studio $vsMajor; install a newer CMake." }

# The newest installed MSVC with a compiler for $arch. MSBuild otherwise takes the
# toolset named by VC\Auxiliary\Build's default files, which can point at an older
# side-by-side MSVC that lacks that compiler.
function Find-Msvc([string]$arch) {
  Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Directory |
    Where-Object { Test-Path (Join-Path $_.FullName "bin\Host*\$arch\cl.exe") } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1 -ExpandProperty Name
}

# Configures and builds one architecture with MSVC $msvc.
function Build-WinMR([string]$platform, [string]$msvc, [string]$buildDir, [string]$output, [string[]]$options) {
  # A build folder made by another Visual Studio or MSVC version cannot be
  # reconfigured in place (CMake keeps the compiler it found), so start it again.
  $stamp = Join-Path $buildDir 'winmr-toolset.txt'
  $toolset = "$generator, MSVC $msvc"
  if ((Test-Path $buildDir) -and !((Test-Path $stamp) -and (Get-Content $stamp -Raw).Trim() -eq $toolset)) {
    Write-Output "Reconfiguring $buildDir from scratch for $toolset."
    Remove-Item $buildDir -Recurse -Force
  }
  $previousTools = $env:VCToolsVersion
  $env:VCToolsVersion = $msvc
  try {
    & $cmake -S $PSScriptRoot -B $buildDir -G $generator -A $platform "-DCMAKE_GENERATOR_INSTANCE=$vs" "-DWINMR_OUTPUT:PATH=$output" @options
    if ($LASTEXITCODE) { throw "$platform CMake configuration failed." }
    Set-Content $stamp $toolset
    & $cmake --build $buildDir --config Release --parallel
    if ($LASTEXITCODE) { throw "$platform native build failed." }
  } finally {
    $env:VCToolsVersion = $previousTools
  }
}

# x64 builds everything, including the Total Commander plugin, into $OutputDirectory.
$x64Msvc = Find-Msvc x64
if (!$x64Msvc) { throw 'No MSVC x64 compiler found; repair the Visual Studio C++ workload.' }
$build = Join-Path $PSScriptRoot 'out'
Build-WinMR x64 $x64Msvc $build $OutputDirectory @()
if ($Test) {
  $ctest = Join-Path (Split-Path $cmake) 'ctest.exe'
  & $ctest --test-dir $build -C Release --output-on-failure
  if ($LASTEXITCODE) { throw 'Native tests failed.' }
}
Write-Output "$generator, MSVC $x64Msvc"
Write-Output "Executable: $(Join-Path $OutputDirectory 'WinMR.exe')"
Write-Output "Lister plugin: $(Join-Path $OutputDirectory 'WinMR.wlx64')"
Write-Output "Book converter: $(Join-Path $OutputDirectory 'WinMR-convert.exe')"
Write-Output "Plugin package: $(Join-Path $OutputDirectory 'WinMR_wlx.zip')"

# ARM64 (Surface Pro X and other Windows on ARM PCs) builds WinMR.exe and
# WinMR-convert.exe into $OutputDirectory\arm64. Its tests cannot run on an x64 PC.
if ($NoArm64) { return }
$arm64Msvc = Find-Msvc arm64
if (!$arm64Msvc) {
  Write-Warning 'Skipping the ARM64 build: add "MSVC C++ ARM64/ARM64EC build tools (Latest)" (Microsoft.VisualStudio.Component.VC.Tools.ARM64) in the Visual Studio Installer, or pass -NoArm64.'
  return
}
$arm64Output = Join-Path $OutputDirectory 'arm64'
Build-WinMR ARM64 $arm64Msvc (Join-Path $PSScriptRoot 'out-arm64') $arm64Output @('-DBUILD_TESTING=OFF')
Write-Output "ARM64, MSVC $arm64Msvc"
Write-Output "ARM64 executable: $(Join-Path $arm64Output 'WinMR.exe')"
Write-Output "ARM64 book converter: $(Join-Path $arm64Output 'WinMR-convert.exe')"

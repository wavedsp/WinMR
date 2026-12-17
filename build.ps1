param(
  [switch]$Test,
  [string]$OutputDirectory = (Join-Path $PSScriptRoot 'bin')
)
$ErrorActionPreference = 'Stop'
& (Join-Path $PSScriptRoot 'get-dependencies.ps1')
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Visual Studio C++ desktop build tools are required.' }
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (!(Test-Path $cmake)) { $cmake = (Get-Command cmake -ErrorAction Stop).Source }
$build = Join-Path $PSScriptRoot 'out'
& $cmake -S $PSScriptRoot -B $build -G 'Visual Studio 17 2022' -A x64 "-DWINMR_OUTPUT:PATH=$OutputDirectory"
if ($LASTEXITCODE) { throw 'CMake configuration failed.' }
& $cmake --build $build --config Release --parallel
if ($LASTEXITCODE) { throw 'Native build failed.' }
if ($Test) {
  $ctest = Join-Path (Split-Path $cmake) 'ctest.exe'
  & $ctest --test-dir $build -C Release --output-on-failure
  if ($LASTEXITCODE) { throw 'Native tests failed.' }
}
Write-Output "Executable: $(Join-Path $OutputDirectory 'WinMR.exe')"
Write-Output "Lister plugin: $(Join-Path $OutputDirectory 'WinMR.wlx64')"
Write-Output "Book converter: $(Join-Path $OutputDirectory 'WinMR-convert.exe')"
Write-Output "Plugin package: $(Join-Path $OutputDirectory 'WinMR_wlx.zip')"

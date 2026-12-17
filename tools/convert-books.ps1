<#
.SYNOPSIS
  Converts the UMD, MOBI and AZW3 books in a folder to EPUB, which WinMR and
  other readers open.

.DESCRIPTION
  Each book gets an EPUB beside it with the same name:

  - .umd files are converted by convert-umd.ps1 (beside this script), which
    also writes an editable Markdown copy (book.md) and the cover picture.
  - .mobi, .azw3, .azw and .prc (Kindle) files are converted by Calibre's
    ebook-convert (https://calibre-ebook.com, or
    "winget install calibre.calibre"). Books with DRM cannot be converted.

  Books that already have an EPUB (and, for UMD, a Markdown copy) are
  skipped, so the script can be run again after new books are added; -Force
  converts them again and replaces those files, including edits made to the
  Markdown copy. When one book is in more than one format, only one is
  converted, the first of AZW3, AZW, MOBI, PRC, UMD.

  Runs in Windows PowerShell 5.1 and PowerShell 7. -WhatIf lists what would
  be converted.

.PARAMETER Path
  The folder (or a single book) to convert; the current folder by default.

.PARAMETER Recurse
  Converts the books in the folders below Path too.

.PARAMETER Force
  Converts books again even if they already have an EPUB.

.PARAMETER Calibre
  Calibre's ebook-convert.exe, or the folder it is in, when it is not on
  PATH or in the usual install folder.

.EXAMPLE
  .\tools\convert-books.ps1 C:\Doc\Books -Recurse

.EXAMPLE
  .\tools\convert-books.ps1 C:\Doc\Books -WhatIf
#>
[CmdletBinding(SupportsShouldProcess)]
param(
  [Parameter(Position = 0)][string]$Path = '.',
  [switch]$Recurse,
  [switch]$Force,
  [string]$Calibre
)

$ErrorActionPreference = 'Stop'
$umdTool = Join-Path $PSScriptRoot 'convert-umd.ps1'
# In order of preference when a book is in more than one format.
$formats = '.azw3', '.azw', '.mobi', '.prc', '.umd'

function Find-Calibre {
  if ($Calibre) {
    $exe = if (Test-Path -LiteralPath $Calibre -PathType Container) { Join-Path $Calibre 'ebook-convert.exe' } else { $Calibre }
    if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Calibre's ebook-convert was not found at $exe." }
    return (Resolve-Path -LiteralPath $exe).ProviderPath
  }
  $command = Get-Command ebook-convert -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($command) { return $command.Source }
  foreach ($folder in "$env:ProgramFiles\Calibre2", "${env:ProgramFiles(x86)}\Calibre2", "$env:LOCALAPPDATA\Programs\Calibre2") {
    $exe = Join-Path $folder 'ebook-convert.exe'
    if (Test-Path -LiteralPath $exe -PathType Leaf) { return $exe }
  }
  return $null
}

$root = (Resolve-Path -LiteralPath $Path).ProviderPath
$books = @(Get-ChildItem -LiteralPath $root -File -Recurse:$Recurse | Where-Object { $formats -contains $_.Extension.ToLowerInvariant() })
if (!$books) {
  Write-Host "No UMD, MOBI or AZW3 books in $root$(if (!$Recurse) { ' (use -Recurse for the folders below it)' })."
  return
}

$converted = 0; $skipped = 0; $failed = 0
$calibreExe = $null; $calibreSearched = $false
$groups = $books | Group-Object { Join-Path $_.DirectoryName $_.BaseName } | Sort-Object Name
foreach ($group in $groups) {
  $book, $others = @($group.Group | Sort-Object { [array]::IndexOf($formats, $_.Extension.ToLowerInvariant()) })
  $name = $book.FullName
  foreach ($other in $others) { Write-Host "Skipped $($other.FullName): the book is converted from $($book.Extension)." -ForegroundColor DarkGray; $skipped++ }

  $target = Join-Path $book.DirectoryName ($book.BaseName + '.epub')
  $isUmd = $book.Extension -ieq '.umd'
  $outputs = @($target)
  if ($isUmd) { $outputs += Join-Path $book.DirectoryName ($book.BaseName + '.md') }
  $existing = @($outputs | Where-Object { Test-Path -LiteralPath $_ })
  if ($existing -and !$Force) {
    Write-Host "Skipped ${name}: $(Split-Path $existing[0] -Leaf) already exists (use -Force to convert again)." -ForegroundColor DarkGray
    $skipped++
    continue
  }
  if (!$PSCmdlet.ShouldProcess($name, 'Convert to EPUB')) { continue }

  try {
    if ($isUmd) {
      $output = & $umdTool -Path $name -Force:$Force
      Write-Verbose ($output -join "`n")
    } else {
      if (!$calibreSearched) {
        $calibreExe = Find-Calibre; $calibreSearched = $true
        if (!$calibreExe) {
          throw 'Calibre is needed for this format: install it from https://calibre-ebook.com (or "winget install calibre.calibre"), or give its folder with -Calibre.'
        }
      }
      if (!$calibreExe) { throw 'Calibre is needed for this format (see above).' }
      # Calibre picks the output format from the extension, so the partial
      # file ends in .epub too; it replaces the target only when complete.
      $partial = Join-Path $book.DirectoryName ($book.BaseName + '.converting.epub')
      $saved = $ErrorActionPreference
      $ErrorActionPreference = 'Continue'   # Calibre writes progress to stderr
      try { $log = & $calibreExe $name $partial 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $saved }
      if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $partial)) {
        Remove-Item -LiteralPath $partial -ErrorAction SilentlyContinue
        if ($log -match 'DRMError') { throw 'the book has DRM, which Calibre cannot remove.' }
        throw "Calibre could not convert it (exit code $LASTEXITCODE): $(($log | Where-Object { $_.Trim() } | Select-Object -Last 1).Trim())"
      }
      Move-Item -LiteralPath $partial -Destination $target -Force
      Write-Verbose ($log -join "`n")
    }
    Write-Host "Converted $name to $(Split-Path $target -Leaf)$(if ($isUmd) { ' and .md' })." -ForegroundColor Green
    $converted++
  } catch {
    Write-Host "Failed ${name}: $($_.Exception.Message)" -ForegroundColor Red
    $failed++
  }
}

Write-Host "$converted converted, $skipped skipped, $failed failed."
if ($failed) { exit 1 }

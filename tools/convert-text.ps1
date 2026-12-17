<#
.SYNOPSIS
  Converts a text file in a legacy encoding (GBK, Big5, Shift-JIS, ...) to
  UTF-8 so WinMR shows it correctly on any Windows.

.DESCRIPTION
  WinMR reads a file without a byte order mark as UTF-8 when it is valid
  UTF-8, and otherwise in the Windows ANSI code page, which on an English
  Windows is Windows-1252, so a Chinese GBK book comes out garbled. This
  script decodes the file and writes it again as UTF-8 with a byte order
  mark, which WinMR, Notepad and other editors all recognise.

  The encoding is detected unless -Encoding is given: a UTF-8 or UTF-16 byte
  order mark, then valid UTF-8, then GB18030 (which includes GBK and
  GB2312). Use -Encoding for anything else, e.g. big5, shift_jis or 1252.

  WinMR reads .txt files as Markdown and finds their chapter lines itself.
  With -Headings the first line becomes the title and chapter lines
  ("第一章 ...", "第十回", "Chapter 3", 序言, 后记, ..., or "1.标题" lines
  numbered 1, 2, 3 after blank lines) are written as Markdown headings, for
  other Markdown viewers. The GBK A3 A0 indent (U+E5E5, drawn as a box)
  becomes a full-width space.

.EXAMPLE
  .\tools\convert-text.ps1 'C:\Doc\Books\风雪定陵.txt' -Headings
  Writes C:\Doc\Books\风雪定陵.utf8.txt.

.EXAMPLE
  .\tools\convert-text.ps1 old.txt -Encoding big5 -OutFile new.txt
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory, Position = 0)][string]$Path,
  [string]$OutFile,
  [string]$Encoding = 'auto',
  [switch]$Headings,
  [switch]$Force
)

$ErrorActionPreference = 'Stop'

# PowerShell 7 (.NET Core) has only the Unicode encodings until the code
# page provider is registered; Windows PowerShell 5.1 has them all.
if ($PSVersionTable.PSEdition -eq 'Core') {
  [Text.Encoding]::RegisterProvider([Text.CodePagesEncodingProvider]::Instance)
}

function Get-StrictEncoding([string]$Name) {
  $fallback = [Text.DecoderFallback]::ExceptionFallback
  $encoder = [Text.EncoderFallback]::ExceptionFallback
  if ($Name -match '^\d+$') { return [Text.Encoding]::GetEncoding([int]$Name, $encoder, $fallback) }
  return [Text.Encoding]::GetEncoding($Name, $encoder, $fallback)
}

# Decodes with the given encoding, or returns $null when the bytes are not
# valid in it.
function Read-Strict([byte[]]$Bytes, [int]$Offset, [string]$Name) {
  try { return (Get-StrictEncoding $Name).GetString($Bytes, $Offset, $Bytes.Length - $Offset) }
  catch [Text.DecoderFallbackException] { return $null }
}

$source = (Resolve-Path -LiteralPath $Path).ProviderPath
$bytes = [IO.File]::ReadAllBytes($source)

$text = $null
$found = $null
if ($Encoding -ne 'auto') {
  $text = (Get-StrictEncoding $Encoding).GetString($bytes)
  $found = $Encoding
} elseif ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) {
  $text = Read-Strict $bytes 3 'utf-8'
  $found = 'UTF-8 with byte order mark'
} elseif ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) {
  $text = Read-Strict $bytes 2 'utf-16'
  $found = 'UTF-16 LE'
} elseif ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFE -and $bytes[1] -eq 0xFF) {
  $text = Read-Strict $bytes 2 'unicodeFFFE'
  $found = 'UTF-16 BE'
} else {
  foreach ($candidate in @(@('utf-8', 'UTF-8'), @('gb18030', 'GB18030 (GBK, GB2312)'))) {
    $text = Read-Strict $bytes 0 $candidate[0]
    if ($null -ne $text) { $found = $candidate[1]; break }
  }
}
if ($null -eq $text) {
  throw "Cannot tell the encoding of $source. Give it with -Encoding, e.g. -Encoding big5."
}
if ($text.Length -gt 0 -and $text[0] -eq [char]0xFEFF) { $text = $text.Substring(1) }
# GBK leaves A3 A0 undefined and .NET decodes it to the private-use U+E5E5,
# which fonts draw as a box; old Chinese text tools wrote it as the
# full-width space that indents a paragraph.
$text = $text.Replace([char]0xE5E5, [char]0x3000)

$headingCount = 0
if ($Headings) {
  $newline = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
  $lines = $text -split "`r?`n"
  # A chapter line is short, is not a numbered list item (a contents page),
  # and is one of: 第<number><unit> with an optional title, a named front
  # or back part, or "Chapter <n>".
  $number = '[0-9０-９零〇一二三四五六七八九十百千两]+'
  $chapter = "^(?![0-9０-９]+[.)、．])(第$number[章回节卷部篇集](\s.*)?|(序|序言|自序|前言|引子|楔子|目录|尾声|后记|跋|结束语|附录)(\s.*)?|.*（代[序跋]）|(Chapter|CHAPTER|Part|PART)\s+\S+.*|(Prologue|Epilogue|Preface|Contents)\s*)$"
  # "1.“犯强汉者，虽远必诛！”" after a blank line is a chapter when such
  # lines run 1, 2, 3 for at least three; the longest run wins, so a short
  # contents list before the chapters does not count.
  $numbered = @{}
  $run = @(); $best = @()
  for ($i = 1; $i -lt $lines.Count; $i++) {
    $line = $lines[$i].Trim([char[]]" `t　")
    if ($lines[$i - 1].Trim([char[]]" `t　") -or $line.Length -gt 40 -or
      $line -notmatch '^([0-9]{1,3})[.．、](?![\s0-9　])[^\x00-\x7f].*(?<![。，；：])$' -or $line.Substring($matches[1].Length + 1) -cmatch $chapter) { continue }
    $n = [int]$matches[1]
    if ($run.Count -and $n -eq $run[-1].N + 1) { $run += @{ N = $n; I = $i } }
    elseif ($n -eq 1) { $run = @(@{ N = $n; I = $i }) }
    if ($run.Count -ge $best.Count) { $best = $run }
  }
  if ($best.Count -ge 3) { foreach ($entry in $best) { $numbered[$entry.I] = $true } }
  $titled = $false
  for ($i = 0; $i -lt $lines.Count; $i++) {
    $line = $lines[$i].Trim([char[]]" `t　")
    if (!$line) { continue }
    if (!$titled) {
      $lines[$i] = "# $line"
      $titled = $true
      $headingCount++
      continue
    }
    if ($numbered[$i] -or ($line.Length -le 40 -and $line -cmatch $chapter)) {
      # A blank line before and after keeps the heading out of a paragraph.
      $lines[$i] = "$newline## $line$newline"
      $headingCount++
    }
  }
  $text = $lines -join $newline
}

if (!$OutFile) {
  $OutFile = Join-Path (Split-Path $source) ([IO.Path]::GetFileNameWithoutExtension($source) + '.utf8.txt')
}
$target = [IO.Path]::GetFullPath($OutFile)
if ($target -eq $source -and !$Force) { throw 'The output would replace the input file. Use -Force to allow it.' }
if ((Test-Path -LiteralPath $target) -and $target -ne $source -and !$Force) {
  throw "$target already exists. Use -Force to replace it."
}
[IO.File]::WriteAllText($target, $text, (New-Object Text.UTF8Encoding $true))

$summary = "Read $source as $found; wrote $target as UTF-8 ($($text.Length) characters"
if ($Headings) { $summary += ", $headingCount headings" }
Write-Output "$summary)."

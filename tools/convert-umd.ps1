<#
.SYNOPSIS
  Converts a UMD e-book (the old 掌上书院 phone format) to EPUB, which WinMR
  and other readers open.

.DESCRIPTION
  A text UMD holds the book's title, author and other details, its text as
  zlib-compressed UTF-16 blocks, a table of chapter titles and where each
  chapter starts, and sometimes a cover picture. This script reads them and
  writes an EPUB 3 book (with an EPUB 2 table of contents too, for older
  readers): one page per chapter, each paragraph of the UMD text a paragraph,
  and the chapter titles as the table of contents.

  It also writes the book as Markdown (book.md, with the cover picture as
  book.cover.gif or .jpg/.png beside it), which is much easier to edit than
  an EPUB: "#" is the book title, "##" each chapter, and the chapter lines
  found in the text are headings below them.

  Comic UMD files (pages of pictures) are not supported: the format was never
  published and no sample is known to test against.

  Runs in Windows PowerShell 5.1 and PowerShell 7 with nothing else to install.

.EXAMPLE
  .\tools\convert-umd.ps1 'C:\Doc\Books\明朝那些事儿.umd'
  Writes C:\Doc\Books\明朝那些事儿.epub and 明朝那些事儿.md (plus the cover picture).

.EXAMPLE
  Get-ChildItem C:\Doc\Books\*.umd | ForEach-Object { .\tools\convert-umd.ps1 $_.FullName }
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory, Position = 0)][string]$Path,
  [string]$OutFile,
  [switch]$Force
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression

# EPUB needs a ZIP whose first entry, "mimetype", is stored uncompressed,
# which Windows PowerShell's ZipArchive cannot write, so the ZIP is written
# here; only the CRC-32 is compiled, as it is slow in script.
if (-not ('WinMRTools.Crc32' -as [type])) {
  Add-Type -TypeDefinition @'
namespace WinMRTools {
  public static class Crc32 {
    static readonly uint[] table = Make();
    static uint[] Make() {
      var t = new uint[256];
      for (uint n = 0; n < 256; n++) {
        uint c = n;
        for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320 ^ (c >> 1) : c >> 1;
        t[n] = c;
      }
      return t;
    }
    public static uint Compute(byte[] data) {
      uint c = 0xFFFFFFFF;
      foreach (byte b in data) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
      return c ^ 0xFFFFFFFF;
    }
  }
}
'@
}

# ---------------------------------------------------------------- reading UMD
# After the 4 byte signature the file is a chain of blocks:
#   '#' id(1) flags(2) length(1) data(length - 5)    book details and pointers
#   '$' key(4) length(4) data(length - 9)             text, tables and cover
# The pointer blocks name the key of the '$' block they refer to.

$source = (Resolve-Path -LiteralPath $Path).ProviderPath
$bytes = [IO.File]::ReadAllBytes($source)
if ($bytes.Length -lt 32 -or $bytes[0] -ne 0x89 -or $bytes[1] -ne 0x9B -or $bytes[2] -ne 0x9A -or $bytes[3] -ne 0xDE) {
  throw "$source is not a UMD book."
}

$details = @{}      # function id -> data
$blocks = @{}       # key -> data
$order = New-Object Collections.Generic.List[uint32]
$at = 4
while ($at + 5 -le $bytes.Length) {
  $tag = $bytes[$at]
  if ($tag -eq 0x23) {
    $id = $bytes[$at + 1]
    $length = $bytes[$at + 4]
    if ($length -lt 5 -or $at + $length -gt $bytes.Length) { Write-Warning 'The UMD file is damaged; reading stopped early.'; break }
    $data = New-Object byte[] ($length - 5)
    [Array]::Copy($bytes, $at + 5, $data, 0, $length - 5)
    $details[[int]$id] = $data
    $at += $length
    if ($id -eq 0x0C) { break }                      # end of book
  } elseif ($tag -eq 0x24) {
    if ($at + 9 -gt $bytes.Length) { Write-Warning 'The UMD file is damaged; reading stopped early.'; break }
    $key = [BitConverter]::ToUInt32($bytes, $at + 1)
    $length = [BitConverter]::ToUInt32($bytes, $at + 5)
    if ($length -lt 9 -or $at + $length -gt $bytes.Length) { Write-Warning 'The UMD file is damaged; reading stopped early.'; break }
    $data = New-Object byte[] ($length - 9)
    [Array]::Copy($bytes, $at + 9, $data, 0, $length - 9)
    $blocks[$key] = $data
    $order.Add($key)
    $at += $length
  } else {
    Write-Warning ('Unknown UMD block 0x{0:x2} at byte {1}; reading stopped there.' -f $tag, $at)
    break
  }
}

function Get-Text([byte[]]$Data) {
  if (!$Data) { return '' }
  $value = [Text.Encoding]::Unicode.GetString($Data).Replace([string][char]0, '').Trim()
  # Placeholders some tools write for a missing detail.
  if ($value -match '^[（(]?(无|未知|none|unknown)[)）]?$') { return '' }
  return $value
}
function Get-Pointer([int]$Id, [int]$Offset = 0) {
  $data = $details[$Id]
  if ($data -and $data.Length -ge $Offset + 4) { return [BitConverter]::ToUInt32($data, $Offset) }
  return $null
}
# Text blocks are zlib streams; a few files store them as they are.
function Expand-Block([byte[]]$Data) {
  if ($Data.Length -gt 2 -and ($Data[0] -band 0x0F) -eq 8 -and (($Data[0] * 256 + $Data[1]) % 31) -eq 0) {
    try {
      $packed = New-Object IO.MemoryStream($Data, 2, ($Data.Length - 2))
      $inflate = New-Object IO.Compression.DeflateStream($packed, [IO.Compression.CompressionMode]::Decompress)
      $output = New-Object IO.MemoryStream
      $inflate.CopyTo($output)
      return , $output.ToArray()
    } catch { Write-Warning "A text block could not be decompressed: $($_.Exception.Message)" }
  }
  return , $Data
}

$kind = $details[1]
if ($kind -and $kind.Length -ge 1 -and $kind[0] -eq 2) {
  throw "$source is a comic UMD (pages of pictures); only text UMD books can be converted."
}

$book = @{
  Title = Get-Text $details[2]; Author = Get-Text $details[3]; Publisher = Get-Text $details[8]
  Date = (@((Get-Text $details[4]), (Get-Text $details[5]), (Get-Text $details[6])) | Where-Object { $_ }) -join '-'
}
if (!$book.Title) { $book.Title = [IO.Path]::GetFileNameWithoutExtension($source) }

$listKey = Get-Pointer 0x81
$offsetsKey = Get-Pointer 0x83
$titlesKey = Get-Pointer 0x84
$coverKey = Get-Pointer 0x82 1

# The text, in the order of the list of text blocks, else every block that
# is not a table or the cover.
$content = New-Object IO.MemoryStream
$textKeys = @()
if ($null -ne $listKey -and $blocks.ContainsKey($listKey)) {
  $list = $blocks[$listKey]
  $textKeys = @(for ($i = 0; $i + 4 -le $list.Length; $i += 4) { [BitConverter]::ToUInt32($list, $i) }) |
    Where-Object { $blocks.ContainsKey($_) }
}
if (!$textKeys) {
  $tables = @($listKey, $offsetsKey, $titlesKey, $coverKey) | Where-Object { $null -ne $_ }
  $textKeys = $order | Where-Object { $tables -notcontains $_ }
}
foreach ($key in $textKeys) {
  $part = Expand-Block $blocks[$key]
  $content.Write($part, 0, $part.Length)
}
$text = $content.ToArray()
$declared = Get-Pointer 0x0B
if ($declared -and $declared -lt $text.Length) { [Array]::Resize([ref]$text, [int]$declared) }
if ($text.Length -eq 0) { throw "No text was found in $source." }

# Chapters start at byte offsets into the text.
$offsets = @()
if ($null -ne $offsetsKey -and $blocks.ContainsKey($offsetsKey)) {
  $table = $blocks[$offsetsKey]
  $offsets = @(for ($i = 0; $i + 4 -le $table.Length; $i += 4) { [BitConverter]::ToUInt32($table, $i) })
}
$titles = @()
if ($null -ne $titlesKey -and $blocks.ContainsKey($titlesKey)) {
  $table = $blocks[$titlesKey]
  $titles = @(for ($i = 0; $i -lt $table.Length; $i += 1 + $table[$i]) {
    $size = [Math]::Min([int]$table[$i], $table.Length - $i - 1)
    $name = New-Object byte[] ([Math]::Max($size, 0))
    if ($size -gt 0) { [Array]::Copy($table, $i + 1, $name, 0, $size) }
    Get-Text $name
  })
}

$count = [Math]::Min($offsets.Count, $titles.Count)
$ordered = $count -gt 0
for ($i = 0; $i -lt $count; $i++) {
  if ($offsets[$i] -gt $text.Length -or ($i -gt 0 -and $offsets[$i] -lt $offsets[$i - 1])) { $ordered = $false }
}
if ($offsets.Count -ne $titles.Count) { Write-Warning "The UMD has $($offsets.Count) chapter starts but $($titles.Count) titles; using the first $count." }
$chapters = @()
if ($ordered) {
  for ($i = 0; $i -lt $count; $i++) {
    # UTF-16 text: offsets fall on even bytes.
    $start = [int]($offsets[$i] - $offsets[$i] % 2)
    $end = if ($i + 1 -lt $count) { [int]($offsets[$i + 1] - $offsets[$i + 1] % 2) } else { $text.Length - ($text.Length % 2) }
    $title = if ($titles[$i]) { $titles[$i] } else { "第$($i + 1)章" }
    $chapters += , @{ Title = $title; Text = [Text.Encoding]::Unicode.GetString($text, $start, $end - $start) }
  }
  # Text before the first chapter, such as a preface.
  if ($offsets[0] -ge 2) {
    $before = [Text.Encoding]::Unicode.GetString($text, 0, [int]($offsets[0] - $offsets[0] % 2))
    if ($before.Trim()) { $chapters = @(, @{ Title = $book.Title; Text = $before }) + $chapters }
  }
} else {
  if ($count -gt 0) { Write-Warning 'The chapter table does not fit the text; the book is written as one chapter.' }
  $chapters = @(, @{ Title = $book.Title; Text = [Text.Encoding]::Unicode.GetString($text, 0, $text.Length - ($text.Length % 2)) })
}

$cover = $null
if ($null -ne $coverKey -and $blocks.ContainsKey($coverKey)) {
  $picture = $blocks[$coverKey]
  if ($picture.Length -gt 3 -and $picture[0] -eq 0xFF -and $picture[1] -eq 0xD8) { $cover = @{ Data = $picture; Name = 'cover.jpg'; Type = 'image/jpeg' } }
  elseif ($picture.Length -gt 8 -and $picture[0] -eq 0x89 -and $picture[1] -eq 0x50) { $cover = @{ Data = $picture; Name = 'cover.png'; Type = 'image/png' } }
  elseif ($picture.Length -gt 6 -and $picture[0] -eq 0x47 -and $picture[1] -eq 0x49) { $cover = @{ Data = $picture; Name = 'cover.gif'; Type = 'image/gif' } }
  elseif ($picture.Length -gt 2 -and $picture[0] -eq 0x42 -and $picture[1] -eq 0x4D) {
    # EPUB has no BMP; make it a PNG.
    try {
      Add-Type -AssemblyName System.Drawing
      $image = [Drawing.Image]::FromStream((New-Object IO.MemoryStream(, $picture)))
      $png = New-Object IO.MemoryStream
      $image.Save($png, [Drawing.Imaging.ImageFormat]::Png)
      $image.Dispose()
      $cover = @{ Data = $png.ToArray(); Name = 'cover.png'; Type = 'image/png' }
    } catch { Write-Warning 'The BMP cover could not be converted and is left out.' }
  } else { Write-Warning 'The cover picture is in an unknown format and is left out.' }
}

# --------------------------------------------------------------- writing EPUB
function ConvertTo-XmlText([string]$Value) {
  # Characters XML does not allow, then the markup characters.
  $Value = [regex]::Replace($Value, '[\x00-\x08\x0B\x0C\x0E-\x1F\uFFFE\uFFFF]|[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(?<![\uD800-\uDBFF])[\uDC00-\uDFFF]', '')
  return $Value.Replace('&', '&amp;').Replace('<', '&lt;').Replace('>', '&gt;').Replace('"', '&quot;')
}

function ConvertTo-MarkdownText([string]$Value) {
  $Value = [regex]::Replace($Value, '[\x00-\x08\x0B\x0C\x0E-\x1F]', '')
  # Characters that would start emphasis, code, links or HTML, then the
  # marks that make a line a heading, quote, list or rule.
  $Value = [regex]::Replace($Value, '[\\`*_\[\]<>|]', '\$0')
  $Value = [regex]::Replace($Value, '^([-+=#~])', '\$1')
  return [regex]::Replace($Value, '^(\d+)([.)])', '$1\$2')
}

$utf8 = New-Object Text.UTF8Encoding $false
$entries = New-Object Collections.Generic.List[object]
function Add-Entry([string]$Name, $Content, [switch]$Store) {
  # Assigned in the branches: an "if" expression would unroll the bytes.
  if ($Content -is [byte[]]) { $data = $Content } else { $data = $utf8.GetBytes([string]$Content) }
  $entries.Add(@{ Name = $Name; Data = $data; Store = [bool]$Store })
}

$sample = [Text.Encoding]::Unicode.GetString($text, 0, [Math]::Min($text.Length - ($text.Length % 2), 8000))
$language = if ($sample -match '[\u4E00-\u9FFF]') { 'zh' } else { 'en' }
$identifier = 'urn:uuid:' + [guid]::NewGuid()
$modified = (Get-Date).ToUniversalTime().ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
$xhtml = '<?xml version="1.0" encoding="utf-8"?>' + "`n" + '<!DOCTYPE html>' + "`n" +
  "<html xmlns=`"http://www.w3.org/1999/xhtml`" xmlns:epub=`"http://www.idpf.org/2007/ops`" xml:lang=`"$language`" lang=`"$language`">`n"

Add-Entry 'mimetype' 'application/epub+zip' -Store
Add-Entry 'META-INF/container.xml' @'
<?xml version="1.0" encoding="utf-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>
'@
Add-Entry 'OEBPS/style.css' "h1 { font-size: 1.4em; margin: 1em 0; }`nh2 { font-size: 1.2em; margin: 1em 0; }`np { text-indent: 2em; margin: 0.3em 0; }`n.cover { text-align: center; }`n.cover img { max-width: 100%; max-height: 100%; }`n"

$manifest = New-Object Text.StringBuilder
$spine = New-Object Text.StringBuilder
$nav = New-Object Text.StringBuilder
$ncx = New-Object Text.StringBuilder
$paragraphCount = 0
if ($cover) {
  Add-Entry "OEBPS/$($cover.Name)" $cover.Data
  Add-Entry 'OEBPS/cover.xhtml' ($xhtml + "<head><title>$(ConvertTo-XmlText $book.Title)</title><link rel=`"stylesheet`" href=`"style.css`"/></head>`n" +
    "<body><div class=`"cover`"><img src=`"$($cover.Name)`" alt=`"$(ConvertTo-XmlText $book.Title)`"/></div></body>`n</html>`n")
  [void]$manifest.Append("    <item id=`"cover-image`" href=`"$($cover.Name)`" media-type=`"$($cover.Type)`" properties=`"cover-image`"/>`n")
  [void]$manifest.Append("    <item id=`"cover`" href=`"cover.xhtml`" media-type=`"application/xhtml+xml`"/>`n")
  [void]$spine.Append("    <itemref idref=`"cover`" linear=`"no`"/>`n")
}
# Many UMD books list only their volumes, or nothing, as chapters; chapter
# lines in the text ("第一章 ...", "第01章", 序言, "Chapter 3", ...) become
# headings below them, each starting a page. The rule is the one of
# convert-text.ps1 -Headings.
$number = '[0-9０-９零〇一二三四五六七八九十百千两]+'
$chapterLine = "^(?![0-9０-９]+[.)、．])(第$number[章回节卷部篇集](\s.*)?|(序|序言|自序|前言|引子|楔子|尾声|后记|跋|结束语|附录)(\s.*)?|.*（代[序跋]）|(Chapter|CHAPTER|Part|PART)\s+\S+.*|(Prologue|Epilogue|Preface)\s*)$"
$script:pageNumber = 0
$script:page = $null
$script:pageFile = $null
$script:pageHasText = $false
$playOrder = 0
$headingCount = 0
# The Markdown copy: the book title is the "#" heading, so a single chapter
# named like the book adds no heading of its own.
$markdown = New-Object Text.StringBuilder
$singleChapter = $chapters.Count -eq 1 -and ($chapters[0].Title -replace '\s', '') -eq ($book.Title -replace '\s', '')
$chapterLevel = if ($singleChapter) { 1 } else { 2 }
$lineLevel = $chapterLevel + 1
function Close-Page {
  if ($null -eq $script:page) { return }
  [void]$script:page.Append("</body>`n</html>`n")
  Add-Entry "OEBPS/$script:pageFile" $script:page.ToString()
  $script:page = $null
}
# Starts a page for a heading unless the open page holds only headings, and
# returns where the heading is.
function Add-Heading([string]$Title, [int]$Level) {
  if ($null -eq $script:page -or $script:pageHasText) {
    Close-Page
    $script:pageNumber++
    $script:pageFile = 'page{0:d4}.xhtml' -f $script:pageNumber
    $script:page = New-Object Text.StringBuilder
    [void]$script:page.Append($xhtml + "<head><title>$Title</title><link rel=`"stylesheet`" href=`"style.css`"/></head>`n<body>`n")
    [void]$manifest.Append("    <item id=`"p$script:pageNumber`" href=`"$script:pageFile`" media-type=`"application/xhtml+xml`"/>`n")
    [void]$spine.Append("    <itemref idref=`"p$script:pageNumber`"/>`n")
    [void]$script:page.Append("<h$Level>$Title</h$Level>`n")
    return $script:pageFile
  }
  $id = "h$($script:pageNumber)-$($script:page.Length)"
  [void]$script:page.Append("<h$Level id=`"$id`">$Title</h$Level>`n")
  return "$script:pageFile#$id"
}

for ($i = 0; $i -lt $chapters.Count; $i++) {
  $chapter = $chapters[$i]
  $title = ConvertTo-XmlText $chapter.Title
  $href = Add-Heading $title 1
  if (!$singleChapter) { [void]$markdown.Append("## $(ConvertTo-MarkdownText $chapter.Title)`r`n`r`n") }
  $playOrder++
  [void]$nav.Append("      <li><a href=`"$href`">$title</a>")
  [void]$ncx.Append("    <navPoint id=`"n$playOrder`" playOrder=`"$playOrder`"><navLabel><text>$title</text></navLabel><content src=`"$href`"/>`n")
  $children = 0
  $first = $true
  foreach ($line in ($chapter.Text -split "\r\n|[\r\n\u2028\u2029]")) {
    $line = $line.Trim()
    if (!$line) { continue }
    # Most books repeat the chapter title as the chapter's first line.
    if ($first -and ($line -replace '\s', '') -eq ($chapter.Title -replace '\s', '')) { $first = $false; continue }
    $first = $false
    if ($line.Length -le 40 -and $line -cmatch $chapterLine) {
      $heading = ConvertTo-XmlText $line
      $href = Add-Heading $heading 2
      $playOrder++
      $headingCount++
      if ($children -eq 0) { [void]$nav.Append("`n        <ol>`n") }
      $children++
      [void]$nav.Append("          <li><a href=`"$href`">$heading</a></li>`n")
      [void]$ncx.Append("      <navPoint id=`"n$playOrder`" playOrder=`"$playOrder`"><navLabel><text>$heading</text></navLabel><content src=`"$href`"/></navPoint>`n")
      [void]$markdown.Append(('#' * $lineLevel) + " $(ConvertTo-MarkdownText $line)`r`n`r`n")
      continue
    }
    [void]$script:page.Append("<p>$(ConvertTo-XmlText $line)</p>`n")
    [void]$markdown.Append("$(ConvertTo-MarkdownText $line)`r`n`r`n")
    $script:pageHasText = $true
    $paragraphCount++
  }
  if ($children) { [void]$nav.Append("        </ol>`n      ") }
  [void]$nav.Append("</li>`n")
  [void]$ncx.Append("    </navPoint>`n")
}
Close-Page
Add-Entry 'OEBPS/nav.xhtml' ($xhtml + "<head><title>$(ConvertTo-XmlText $book.Title)</title></head>`n<body>`n" +
  "  <nav epub:type=`"toc`" id=`"toc`"><h1>$(ConvertTo-XmlText $book.Title)</h1>`n    <ol>`n$nav    </ol>`n  </nav>`n</body>`n</html>`n")
Add-Entry 'OEBPS/toc.ncx' ("<?xml version=`"1.0`" encoding=`"utf-8`"?>`n<ncx xmlns=`"http://www.daisy.org/z3986/2005/ncx/`" version=`"2005-1`">`n" +
  "  <head><meta name=`"dtb:uid`" content=`"$identifier`"/></head>`n  <docTitle><text>$(ConvertTo-XmlText $book.Title)</text></docTitle>`n" +
  "  <navMap>`n$ncx  </navMap>`n</ncx>`n")

$metadata = "    <dc:identifier id=`"book-id`">$identifier</dc:identifier>`n    <dc:title>$(ConvertTo-XmlText $book.Title)</dc:title>`n" +
  "    <dc:language>$language</dc:language>`n    <meta property=`"dcterms:modified`">$modified</meta>`n"
if ($book.Author) { $metadata += "    <dc:creator>$(ConvertTo-XmlText $book.Author)</dc:creator>`n" }
if ($book.Publisher) { $metadata += "    <dc:publisher>$(ConvertTo-XmlText $book.Publisher)</dc:publisher>`n" }
$date = $null
if ($book.Date -match '^\d{4}(-\d{1,2}){0,2}$') {
  $parts = $book.Date.Split('-'); $date = $parts[0]
  for ($p = 1; $p -lt $parts.Count; $p++) { $date += '-' + $parts[$p].PadLeft(2, '0') }
  $metadata += "    <dc:date>$date</dc:date>`n"
}
if ($cover) { $metadata += "    <meta name=`"cover`" content=`"cover-image`"/>`n" }
Add-Entry 'OEBPS/content.opf' ("<?xml version=`"1.0`" encoding=`"utf-8`"?>`n" +
  "<package xmlns=`"http://www.idpf.org/2007/opf`" version=`"3.0`" unique-identifier=`"book-id`" xml:lang=`"$language`">`n" +
  "  <metadata xmlns:dc=`"http://purl.org/dc/elements/1.1/`">`n$metadata  </metadata>`n  <manifest>`n" +
  "    <item id=`"nav`" href=`"nav.xhtml`" media-type=`"application/xhtml+xml`" properties=`"nav`"/>`n" +
  "    <item id=`"ncx`" href=`"toc.ncx`" media-type=`"application/x-dtbncx+xml`"/>`n" +
  "    <item id=`"css`" href=`"style.css`" media-type=`"text/css`"/>`n$manifest  </manifest>`n" +
  "  <spine toc=`"ncx`">`n$spine  </spine>`n</package>`n")

if (!$OutFile) {
  $OutFile = Join-Path (Split-Path $source) ([IO.Path]::GetFileNameWithoutExtension($source) + '.epub')
}
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutFile)
# The Markdown copy, for editing, and its cover picture go beside the EPUB.
$markdownTarget = [IO.Path]::ChangeExtension($target, '.md')
if ($markdownTarget -eq $target) { throw 'The EPUB file name must not end in .md.' }
$coverTarget = if ($cover) { [IO.Path]::ChangeExtension($target, '.cover' + [IO.Path]::GetExtension($cover.Name)) }
foreach ($file in @($target, $markdownTarget, $coverTarget)) {
  if ($file -and (Test-Path -LiteralPath $file) -and !$Force) { throw "$file already exists. Use -Force to replace it." }
}

$header = "# $(ConvertTo-MarkdownText $book.Title)`r`n`r`n"
$bookDetails = @($book.Author, $book.Publisher, $(if ($date) { $date } else { $book.Date })) | Where-Object { $_ }
if ($bookDetails) { $header += (ConvertTo-MarkdownText ($bookDetails -join ' · ')) + "`r`n`r`n" }
if ($cover) { $header += "![$(ConvertTo-MarkdownText $book.Title)](<$([IO.Path]::GetFileName($coverTarget))>)`r`n`r`n" }
[void]$markdown.Insert(0, $header)

# A plain ZIP: local headers with the data, then the central directory.
$now = Get-Date
$dosTime = [uint16](($now.Hour -shl 11) -bor ($now.Minute -shl 5) -bor [int][Math]::Floor($now.Second / 2))
$dosDate = [uint16]((($now.Year - 1980) -shl 9) -bor ($now.Month -shl 5) -bor $now.Day)
$stream = New-Object IO.MemoryStream
$writer = New-Object IO.BinaryWriter($stream)
$directory = New-Object IO.MemoryStream
$listing = New-Object IO.BinaryWriter($directory)
foreach ($entry in $entries) {
  $name = $utf8.GetBytes($entry.Name)
  $crc = [WinMRTools.Crc32]::Compute([byte[]]$entry.Data)
  [byte[]]$stored = $entry.Data
  $method = 0
  if (!$entry.Store) {
    $packed = New-Object IO.MemoryStream
    $deflate = New-Object IO.Compression.DeflateStream($packed, [IO.Compression.CompressionLevel]::Optimal, $true)
    $deflate.Write($entry.Data, 0, $entry.Data.Length)
    $deflate.Dispose()
    if ($packed.Length -lt $entry.Data.Length) { $stored = $packed.ToArray(); $method = 8 }
  }
  $offset = [uint32]$stream.Position
  $writer.Write([uint32]0x04034B50); $writer.Write([uint16]20); $writer.Write([uint16]0x0800); $writer.Write([uint16]$method)
  $writer.Write($dosTime); $writer.Write($dosDate); $writer.Write([uint32]$crc)
  $writer.Write([uint32]$stored.Length); $writer.Write([uint32]$entry.Data.Length)
  $writer.Write([uint16]$name.Length); $writer.Write([uint16]0); $writer.Write($name); $writer.Write($stored)
  $listing.Write([uint32]0x02014B50); $listing.Write([uint16]20); $listing.Write([uint16]20); $listing.Write([uint16]0x0800)
  $listing.Write([uint16]$method); $listing.Write($dosTime); $listing.Write($dosDate); $listing.Write([uint32]$crc)
  $listing.Write([uint32]$stored.Length); $listing.Write([uint32]$entry.Data.Length); $listing.Write([uint16]$name.Length)
  $listing.Write([uint16]0); $listing.Write([uint16]0); $listing.Write([uint16]0); $listing.Write([uint16]0)
  $listing.Write([uint32]0); $listing.Write($offset); $listing.Write($name)
}
$listing.Flush()
$start = [uint32]$stream.Position
$writer.Write($directory.ToArray())
$writer.Write([uint32]0x06054B50); $writer.Write([uint16]0); $writer.Write([uint16]0)
$writer.Write([uint16]$entries.Count); $writer.Write([uint16]$entries.Count)
$writer.Write([uint32]$directory.Length); $writer.Write($start); $writer.Write([uint16]0)
$writer.Flush()
[IO.File]::WriteAllBytes($target, $stream.ToArray())
[IO.File]::WriteAllText($markdownTarget, $markdown.ToString().TrimEnd() + "`r`n", (New-Object Text.UTF8Encoding $true))
if ($cover) { [IO.File]::WriteAllBytes($coverTarget, $cover.Data) }

$chapterWord = if ($chapters.Count -eq 1) { 'chapter' } else { 'chapters' }
$lineWord = if ($headingCount -eq 1) { 'chapter line' } else { 'chapter lines' }
$summary = "Read $source; wrote $target ($($chapters.Count) $chapterWord with $headingCount $lineWord found in the text, $paragraphCount paragraphs"
if ($cover) { $summary += ', a cover' }
Write-Output "$summary)."
Write-Output "Wrote $markdownTarget$(if ($cover) { " and $coverTarget" }) for editing."

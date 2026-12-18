param()
# Provides the native sources in git-ignored folders: native\md4c (Markdown parser),
# native\pdfio (PDF bookmarks), native\zlib (used by PDFio) and native\cedict (the
# CC-CEDICT dictionary for the translation popup, with jieba's word counts that
# rank its English lookups). Each archive or file comes
# from the download cache, the WAVEDSP_DEPS_MIRROR folder or its pinned URL (all
# checked against the SHA-256 in native-dependencies.json). If a pinned archive has
# disappeared upstream, the newest upstream version is used with a warning, and if
# nothing works the script stops with an error saying what to do (download-helper.ps1).
# CMakeLists.txt compiles the native folders when they exist. A stamp file skips the
# unpacking when a folder already holds the same archive.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$lock = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'native-dependencies.json') -Raw | ConvertFrom-Json
$cache = Join-Path $PSScriptRoot 'artifacts\downloads'
. (Join-Path $PSScriptRoot 'download-helper.ps1')

function Install-Source([string]$Name, $Dependency, [string[]]$Required) {
    $target = Join-Path $PSScriptRoot "native\$Name"
    $stampText = "$Name $($Dependency.Version) $($Dependency.Sha256)"
    $stamp = Join-Path $target 'dependency.stamp'
    if ((Test-Path -LiteralPath (Join-Path $target $Required[0])) -and (Test-Path -LiteralPath $stamp) -and
        ((Get-Content -LiteralPath $stamp -Raw).Trim() -eq $stampText)) {
        Write-Output "$Name $($Dependency.Version) is ready."
        return
    }
    $stage = Join-Path $PSScriptRoot ("artifacts\$Name-" + [guid]::NewGuid().ToString('N'))
    try {
        [IO.Directory]::CreateDirectory($stage) | Out-Null
        # Windows' bsdtar unpacks .tar.gz without extra tools.
        & tar.exe -xzf $Dependency.Path -C $stage
        if ($LASTEXITCODE -ne 0) { throw "$Name $($Dependency.Version) extraction failed." }
        $source = Get-ChildItem -LiteralPath $stage -Directory | Select-Object -First 1 -ExpandProperty FullName
        foreach ($file in $Required) {
            if (-not $source -or -not (Test-Path -LiteralPath (Join-Path $source $file))) { throw "The $Name $($Dependency.Version) archive has no $file." }
        }
        if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
        [IO.Directory]::CreateDirectory((Split-Path $target)) | Out-Null
        Move-Item -LiteralPath $source -Destination $target
        [IO.File]::WriteAllText($stamp, $stampText)
    }
    finally {
        if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
    }
    $note = if ($Dependency.Pinned) { 'Verified' } else { 'Prepared (not pinned, see the warning above)' }
    Write-Output "$note $Name $($Dependency.Version)."
}

$md4c = Get-Dependency -Name 'md4c' -Entry $lock.md4c -Cache $cache -FileName { param($v) "md4c-$v.tar.gz" } -Latest {
    # md4c publishes tags (v0.6.0, release-0.5.3, ...), not GitHub release assets.
    $tags = Invoke-GitHubApi 'repos/mity/md4c/tags?per_page=30'
    $tag = $tags | Where-Object { ($_.name -replace '^\D+', '') -as [version] } |
        Sort-Object { [version]($_.name -replace '^\D+', '') } -Descending | Select-Object -First 1
    if (-not $tag) { throw 'mity/md4c has no version tags.' }
    [pscustomobject]@{ Version = $tag.name; Url = "https://codeload.github.com/mity/md4c/tar.gz/$($tag.name)" }
}
Install-Source 'md4c' $md4c @('src\md4c.c', 'src\md4c.h', 'src\entity.c', 'LICENSE.md')

$pdfio = Get-Dependency -Name 'pdfio' -Entry $lock.pdfio -Cache $cache -FileName { param($v) "pdfio-$v.tar.gz" } -Latest {
    Get-GitHubReleaseAsset 'michaelrsweet/pdfio' '^pdfio-[\d.]+\.tar\.gz$'
}
Install-Source 'pdfio' $pdfio @('pdfio-file.c', 'pdfio.h', 'pdfio-private.h', 'LICENSE', 'NOTICE')

$zlib = Get-Dependency -Name 'zlib' -Entry $lock.zlib -Cache $cache -FileName { param($v) "zlib-$v.tar.gz" } -Latest {
    Get-GitHubReleaseAsset 'madler/zlib' '^zlib-[\d.]+\.tar\.gz$'
}
Install-Source 'zlib' $zlib @('inflate.c', 'zlib.h', 'LICENSE')

# CC-CEDICT, the Chinese-English dictionary of the translation popup. MDBG
# publishes one URL whose file is replaced daily, so the pinned file usually
# comes from the cache or the mirror; the fallback takes today's file.
$cedict = Get-Dependency -Name 'cedict' -Entry $lock.cedict -Cache $cache -FileName { param($v) "cedict-$v.zip" } -Latest {
    [pscustomobject]@{ Version = (Get-Date).ToUniversalTime().ToString('yyyy-MM-dd'); Url = $lock.cedict.url }
}
$cedictTarget = Join-Path $PSScriptRoot 'native\cedict'
$cedictStamp = Join-Path $cedictTarget 'dependency.stamp'
$cedictStampText = "cedict $($cedict.Version) $($cedict.Sha256)"
if ((Test-Path -LiteralPath (Join-Path $cedictTarget 'cedict_ts.u8')) -and (Test-Path -LiteralPath $cedictStamp) -and
    ((Get-Content -LiteralPath $cedictStamp -Raw).Trim() -eq $cedictStampText)) {
    Write-Output "cedict $($cedict.Version) is ready."
}
else {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($cedict.Path)
    try {
        $entry = $zip.Entries | Where-Object Name -eq 'cedict_ts.u8' | Select-Object -First 1
        if (-not $entry) { throw "The cedict $($cedict.Version) archive has no cedict_ts.u8." }
        [IO.Directory]::CreateDirectory($cedictTarget) | Out-Null
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $cedictTarget 'cedict_ts.u8'), $true)
    }
    finally { $zip.Dispose() }
    [IO.File]::WriteAllText($cedictStamp, $cedictStampText)
    $note = if ($cedict.Pinned) { 'Verified' } else { 'Prepared (not pinned, see the warning above)' }
    Write-Output "$note cedict $($cedict.Version)."
}

# jieba's dict.txt: Chinese word counts that rank the popup's English lookups.
# The pinned URL names a commit, so it does not change.
$jieba = Get-Dependency -Name 'jieba' -Entry $lock.jieba -Cache $cache -FileName { param($v) "jieba-dict-$v.txt" }
$jiebaTarget = Join-Path $cedictTarget 'jieba_dict.txt'
if ((Test-Path -LiteralPath $jiebaTarget) -and (Test-Sha256 $jiebaTarget $jieba.Sha256)) {
    Write-Output "jieba $($jieba.Version.Substring(0, 7)) is ready."
}
else {
    [IO.Directory]::CreateDirectory($cedictTarget) | Out-Null
    Copy-Item -LiteralPath $jieba.Path -Destination $jiebaTarget -Force
    Write-Output "Verified jieba $($jieba.Version.Substring(0, 7))."
}

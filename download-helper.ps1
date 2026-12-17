# Shared by the build scripts (identical copies in winmdv, wplayer and wvista).
#
# Get-Download fetches one file, retrying transient failures. GitHub's release
# CDN sometimes answers 502/504, so one failed request must not break a clean
# build. The file is written to <Path>.part and only renamed when complete, so
# an interrupted download never looks like a corrupt cached file. A 404/410 is
# permanent and fails at once.
#
# Get-Dependency provides one pinned dependency archive, in this order:
#   1. the verified copy in the download cache (no network needed);
#   2. a copy in the folder named by $env:WAVEDSP_DEPS_MIRROR, verified against the pinned SHA-256;
#   3. a newer version chosen by an earlier build because the pinned one had disappeared;
#   4. the pinned URL, verified against the pinned SHA-256;
#   5. the newest upstream version (checked against the upstream SHA-256 digest when one is published).
# Step 5 prints a warning and records its choice in <cache>\resolved-dependencies.json, so
# later builds reuse the same file. If every step fails it throws an error that lists what
# was tried and how to fix it.
function Get-Download([string]$Url, [string]$Path, [int]$TimeoutSec = 180, [int]$Attempts = 5) {
    if (Test-Path -LiteralPath $Path) { return }
    $part = "$Path.part"
    for ($attempt = 1; ; $attempt++) {
        try {
            Invoke-WebRequest $Url -OutFile $part -UseBasicParsing -TimeoutSec $TimeoutSec
            Move-Item -LiteralPath $part -Destination $Path -Force
            return
        }
        catch {
            Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue
            $status = $_.Exception.Response.StatusCode.value__
            if ($status -in 404, 410) { throw "Not found on the server (HTTP $status): $Url" }
            if ($attempt -ge $Attempts) { throw "Download failed after $Attempts attempts: $Url`n$($_.Exception.Message)" }
            $delay = 5 * $attempt
            Write-Warning "Download attempt $attempt of $Attempts failed ($($_.Exception.Message)); retrying in $delay s: $Url"
            Start-Sleep -Seconds $delay
        }
    }
}

function Test-Sha256([string]$Path, [string]$Expected) {
    return [bool]$Expected -and (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -eq $Expected
}

function Invoke-GitHubApi([string]$Path) {
    $headers = @{ 'User-Agent' = 'wavedsp-build'; Accept = 'application/vnd.github+json' }
    if ($env:GITHUB_TOKEN) { $headers.Authorization = "Bearer $env:GITHUB_TOKEN" }
    Invoke-RestMethod "https://api.github.com/$Path" -Headers $headers -UseBasicParsing -TimeoutSec 60
}

# Newest non-prerelease GitHub releases whose tag matches $TagPattern and that carry an
# asset matching $AssetPattern, newest first. Version is the tag without a leading 'v'
# unless $Version (a scriptblock taking the tag) says otherwise.
function Get-GitHubReleaseAsset([string]$Repo, [string]$AssetPattern, [string]$TagPattern = '.', [scriptblock]$Version, [int]$Count = 3) {
    # Piping the variable (not the call) enumerates the JSON array on Windows PowerShell 5.1 too.
    $all = Invoke-GitHubApi "repos/$Repo/releases?per_page=50"
    $releases = $all | Where-Object { -not $_.draft -and -not $_.prerelease -and $_.tag_name -match $TagPattern }
    $found = foreach ($release in $releases) {
        $asset = $release.assets | Where-Object name -match $AssetPattern | Select-Object -First 1
        if (-not $asset) { continue }
        [pscustomobject]@{
            Version = if ($Version) { & $Version $release.tag_name } else { $release.tag_name -replace '^v', '' }
            Url     = $asset.browser_download_url
            Sha256  = if ("$($asset.digest)" -like 'sha256:*') { $asset.digest.Substring(7) } else { $null }
        }
    }
    $found = @($found)
    if (-not $found) { throw "No $Repo release has an asset matching '$AssetPattern'." }
    # Releases are listed by date; numeric versions are ordered highest first (3.13 before 3.9).
    $numeric = @($found | Where-Object { $_.Version -as [version] } | Sort-Object { [version]$_.Version } -Descending)
    $found = $numeric + @($found | Where-Object { -not ($_.Version -as [version]) })
    $found | Select-Object -First $Count
}

function Get-Dependency {
    param(
        [Parameter(Mandatory)][string]$Name,
        [Parameter(Mandatory)]$Entry,              # version, url and sha256 from native-dependencies.json
        [Parameter(Mandatory)][scriptblock]$FileName, # { param($version) ... } -> cache file name
        [scriptblock]$Latest,                      # -> candidates (Version, Url, optional Sha256), newest first
        [Parameter(Mandatory)][string]$Cache,
        [int]$TimeoutSec = 180
    )
    [IO.Directory]::CreateDirectory($Cache) | Out-Null
    function Result($version, $path, $hash, $url, $pinned) {
        [pscustomobject]@{ Name = $Name; Version = $version; Path = $path; Sha256 = $hash; Url = $url; Pinned = $pinned }
    }
    $pinnedFile = & $FileName $Entry.version
    $pinnedPath = Join-Path $Cache $pinnedFile
    if (Test-Path -LiteralPath $pinnedPath) {
        if (Test-Sha256 $pinnedPath $Entry.sha256) { return Result $Entry.version $pinnedPath $Entry.sha256 $Entry.url $true }
        Write-Warning "$($Name): the cached $pinnedFile does not match its pinned SHA-256; getting it again."
        Remove-Item -LiteralPath $pinnedPath -Force
    }
    if ($env:WAVEDSP_DEPS_MIRROR) {
        $mirrored = Join-Path $env:WAVEDSP_DEPS_MIRROR $pinnedFile
        if (Test-Path -LiteralPath $mirrored) {
            if (Test-Sha256 $mirrored $Entry.sha256) {
                Copy-Item -LiteralPath $mirrored -Destination $pinnedPath
                return Result $Entry.version $pinnedPath $Entry.sha256 $Entry.url $true
            }
            Write-Warning "$($Name): $mirrored does not match the pinned SHA-256; ignoring it."
        }
    }

    $recordsPath = Join-Path $Cache 'resolved-dependencies.json'
    $records = if (Test-Path -LiteralPath $recordsPath) { Get-Content -LiteralPath $recordsPath -Raw | ConvertFrom-Json } else { [pscustomobject]@{} }
    $record = $records.$Name
    if ($record -and $record.pinnedVersion -eq $Entry.version) {
        $path = Join-Path $Cache $record.file
        if ((Test-Path -LiteralPath $path) -and (Test-Sha256 $path $record.sha256)) {
            Write-Warning "$Name $($Entry.version) is unavailable; using $Name $($record.version), chosen on $($record.resolved). Update native-dependencies.json to pin it."
            return Result $record.version $path $record.sha256 $record.url $false
        }
    }

    try {
        Get-Download $Entry.url $pinnedPath $TimeoutSec
        if (Test-Sha256 $pinnedPath $Entry.sha256) { return Result $Entry.version $pinnedPath $Entry.sha256 $Entry.url $true }
        Remove-Item -LiteralPath $pinnedPath -Force
        $pinnedError = "the download does not match the pinned SHA-256 $($Entry.sha256)"
    }
    catch { $pinnedError = $_.Exception.Message }

    $latestErrors = @()
    if ($Latest) {
        Write-Warning "$Name $($Entry.version) could not be downloaded ($pinnedError). Looking for the newest version."
        $candidates = @()
        try { $candidates = @(& $Latest) }
        catch { $latestErrors += "finding the newest version failed: $($_.Exception.Message)" }
        foreach ($candidate in $candidates) {
            $file = & $FileName $candidate.Version
            $path = Join-Path $Cache $file
            try {
                if ((Test-Path -LiteralPath $path) -and $candidate.Sha256 -and -not (Test-Sha256 $path $candidate.Sha256)) {
                    Remove-Item -LiteralPath $path -Force
                }
                Get-Download $candidate.Url $path $TimeoutSec 3
                $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
                if ($candidate.Sha256 -and $hash -ne $candidate.Sha256) {
                    Remove-Item -LiteralPath $path -Force
                    throw "the download does not match the SHA-256 published upstream ($($candidate.Sha256))"
                }
                $records | Add-Member -NotePropertyName $Name -Force -NotePropertyValue ([pscustomobject]@{
                    pinnedVersion = $Entry.version
                    version       = $candidate.Version
                    url           = $candidate.Url
                    file          = $file
                    sha256        = $hash
                    upstreamDigest = [bool]$candidate.Sha256
                    resolved      = (Get-Date).ToString('yyyy-MM-dd')
                })
                $records | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $recordsPath -Encoding utf8
                Write-Warning ("$Name $($Entry.version) is no longer available, so the newest version $($candidate.Version) is used instead.`n" +
                    "  URL: $($candidate.Url)`n  SHA-256: $hash`n" +
                    "  Check that the app works with it, then pin it in native-dependencies.json and update the third-party notices.")
                return Result $candidate.Version $path $hash $candidate.Url $false
            }
            catch { $latestErrors += "$Name $($candidate.Version): $($_.Exception.Message)" }
        }
        if (-not $candidates -and -not $latestErrors) { $latestErrors += 'no newer version was found' }
    }
    else { $latestErrors += 'there is no automatic newest-version lookup for this dependency' }

    throw ("Could not get $Name.`n" +
        "  Pinned $Name $($Entry.version): $pinnedError`n" +
        (($latestErrors | ForEach-Object { "  Newest version: $_" }) -join "`n") + "`n" +
        "To fix: copy $pinnedFile (SHA-256 $($Entry.sha256)) into $Cache or into the folder named by WAVEDSP_DEPS_MIRROR, " +
        "or pin an available version in native-dependencies.json.")
}

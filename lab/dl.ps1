# lab/dl.ps1 — download Voica release binaries into lab/
#
# Usage (from a PowerShell prompt):
#   .\dl.ps1                 # latest release
#   .\dl.ps1 -Tag v0.0.3     # a specific release
#
# Requires: network access to github.com and api.github.com.
param([string]$Tag)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Definition
$outDir    = $scriptDir
if (-not (Test-Path $outDir)) {
    New-Item -ItemType Directory -Path $outDir | Out-Null
}

$owner = 'lanly-dev'
$repo  = 'voica'

if ([string]::IsNullOrWhiteSpace($Tag)) {
    $api = "https://api.github.com/repos/$owner/$repo/releases/latest"
    Write-Host "Fetching latest release from $api ..."
} else {
    $api = "https://api.github.com/repos/$owner/$repo/releases/tags/$Tag"
    Write-Host "Fetching release $Tag from $api ..."
}

try {
    $release = Invoke-RestMethod -Uri $api -TimeoutSec 30 `
        -Headers @{ Accept = 'application/vnd.github+json' } `
        -UserAgent 'voica-dl'
} catch {
    Write-Error "Could not reach the GitHub API: $($_.Exception.Message)"
    exit 1
}

$allAssets = @($release.assets)
if ($allAssets.Count -eq 0) {
    Write-Error "Release '$($release.tag_name)' has no downloadable assets."
    exit 1
}

# Windows-compatible assets only: the Windows host, the APE (runs on Windows),
# and the portable .wasm apps (run on any host). Skip the Linux/macOS hosts.
$windowsCompatible = @('voica-win32-x64.exe', 'voica-all.com', 'recorder.wasm', 'streamer.wasm')
$assets = @($allAssets | Where-Object { $windowsCompatible -contains $_.name })
if ($assets.Count -eq 0) {
    Write-Error "Release '$($release.tag_name)' has no Windows-compatible assets."
    exit 1
}

Write-Host ("Release {0}: {1} of {2} asset(s) are Windows-compatible -> {3}" -f $release.tag_name, $assets.Count, $allAssets.Count, $outDir)

foreach ($a in $assets) {
    $url  = $a.browser_download_url
    $name = $a.name
    $out  = Join-Path $outDir $name
    try {
        Write-Host ("  downloading {0} ..." -f $name)
        Invoke-WebRequest -Uri $url -OutFile $out -TimeoutSec 120 -UserAgent 'voica-dl' | Out-Null
        $size = (Get-Item $out).Length
        Write-Host ("    OK  {0}  ({1} bytes)" -f $name, $size)
    } catch {
        Write-Error ("  failed to download {0}: {1}" -f $name, $_.Exception.Message)
        exit 1
    }
}

Write-Host "Done. Test it:  .\voica-win32-x64.exe recorder.wasm   (you are already in lab/)"
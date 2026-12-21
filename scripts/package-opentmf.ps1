# Packs the OpenTMF builds (build-opentmf.cmd) into release\<version>\opentmf\ and writes index.opentmf.json with the real
# SHA-256 of every zip. Nothing is published: the files stay local. A platform whose dist\opentmf\<platform>\ folder
# is missing is left out of the index.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\package-opentmf.ps1
param([string]$Version = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
if (-not $Version) {
    $Version = (Select-String -Path "src\plugin\plugin.h" -Pattern '#define LR_PLUGIN_VERSION "([^"]+)"').Matches[0].Groups[1].Value
}
$out = Join-Path $root "release\$Version\opentmf"
New-Item -ItemType Directory -Force -Path $out | Out-Null
$template = Get-Content -Raw -Encoding UTF8 (Join-Path $root "packaging\opentmf\index.example.json") | ConvertFrom-Json
$product = $template.products.'legacy-randomizer'
$keep = [ordered]@{}
foreach ($platform in "windows-x64", "linux-x64", "android-arm64") {
    $dir = Join-Path $root "dist\opentmf\$platform"
    $key = "$Version+$platform"
    $entry = $product.versions.PSObject.Properties | Where-Object { $_.Name -like "*+$platform" } | Select-Object -First 1
    if (-not (Test-Path $dir) -or -not $entry) { Write-Host "skipped $platform (no build)"; continue }
    # the package root is the folder's content: plugin.json, icon.png, the library; no wrapper folder
    $zip = Join-Path $out "legacy-randomizer-$Version-opentmf-$platform.zip"
    if (Test-Path $zip) { Remove-Item $zip }
    Compress-Archive -Path (Join-Path $dir "*") -DestinationPath $zip
    $hash = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLower()
    $v = $entry.Value
    $v.hash_sha256 = $hash
    $v.download_link = "https://github.com/cheatoskar/legacy-randomizer/releases/download/v$Version/" + (Split-Path -Leaf $zip)
    $keep[$key] = $v
    Write-Host "$key  $hash"
}
$product.versions = [pscustomobject]$keep
$template.PSObject.Properties.Remove("_note")
$json = $template | ConvertTo-Json -Depth 10
[System.IO.File]::WriteAllText((Join-Path $out "index.opentmf.json"), $json, (New-Object System.Text.UTF8Encoding($false)))
Write-Host "wrote $out\index.opentmf.json (not published)"

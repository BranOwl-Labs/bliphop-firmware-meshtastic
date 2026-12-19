<#
.SYNOPSIS
    Copies PictoMesh's portable C99 core library and MeshPocket Gen 1 InkHUD overlay
    into a local clone of https://github.com/meshtastic/firmware.
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$MeshtasticDir
)

$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
$CoreSrc = Join-Path $Root "lib\bliphop_core"
$OverlaySrc = Join-Path $Root "meshtastic_overlay"

if (-not (Test-Path (Join-Path $MeshtasticDir "platformio.ini"))) {
    throw "Target directory '$MeshtasticDir' does not look like a meshtastic/firmware clone (missing platformio.ini)."
}

$OldCoreDst = Join-Path $MeshtasticDir "lib\pictomesh_core"
if (Test-Path $OldCoreDst) { Remove-Item -Recurse -Force $OldCoreDst }
$CoreDst = Join-Path $MeshtasticDir "lib\bliphop_core"
if (Test-Path $CoreDst) {
    Remove-Item -Recurse -Force $CoreDst
}
New-Item -ItemType Directory -Force -Path $CoreDst | Out-Null
Copy-Item -Recurse -Force (Join-Path $CoreSrc "include") $CoreDst
Copy-Item -Recurse -Force (Join-Path $CoreSrc "src") $CoreDst
Copy-Item -Force (Join-Path $CoreSrc "library.json") $CoreDst

Copy-Item -Recurse -Force (Join-Path $OverlaySrc "src\*") (Join-Path $MeshtasticDir "src\")

# Merge PictoMesh OEM boot logo preferences into userPrefs.jsonc (zero upstream C++ changes)
$OemPrefsPath = Join-Path $OverlaySrc "userPrefs.pictomesh.json"
$TargetUserPrefs = Join-Path $MeshtasticDir "userPrefs.jsonc"
if ((Test-Path $OemPrefsPath) -and (Test-Path $TargetUserPrefs)) {
    $OemPrefs = Get-Content -Raw $OemPrefsPath | ConvertFrom-Json
    $Jsonc = Get-Content -Raw $TargetUserPrefs
    foreach ($prop in $OemPrefs.PSObject.Properties) {
        $key = $prop.Name
        $val = ($prop.Value -replace '\\', '\\' -replace '"', '\"')
        $line = '  "' + $key + '": "' + $val + '",'
        $pattern = '(?m)^[ \t]*(?://[ \t]*)?"' + [regex]::Escape($key) + '"[ \t]*:[^\r\n]*'
        if ([regex]::IsMatch($Jsonc, $pattern)) {
            $Jsonc = [regex]::Replace($Jsonc, $pattern, [System.Text.RegularExpressions.MatchEvaluator]{ param($m) $line }, 1)
        } else {
            $Jsonc = [regex]::Replace($Jsonc, '\r?\n\}\s*$', ",`r`n$line`r`n}`r`n", 1)
        }
    }
    [System.IO.File]::WriteAllText($TargetUserPrefs, $Jsonc, (New-Object System.Text.UTF8Encoding($false)))
}

Write-Host "Installed bliphop_core, MeshPocket InkHUD overlay, and PictoMesh boot logo into $MeshtasticDir"
Write-Host "Next: add the 3 wiring hooks listed in README.md and run:"
Write-Host "  pio run -e heltec-mesh-pocket-5000-inkhud"

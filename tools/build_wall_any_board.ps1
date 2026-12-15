<#
.SYNOPSIS
    Builds BlipHop "BlipHopWall" Doodle Wall firmware for ANY Meshtastic board
    using PLATFORMIO_BUILD_FLAGS="-DUSE_BLIPHOP_WALL" (no per-board platformio.ini edits!).

.EXAMPLE
    .\build_wall_any_board.ps1 -Board tracker-t1000-e
    .\build_wall_any_board.ps1 -Board rak4631
    .\build_wall_any_board.ps1 -Board heltec-v3
    .\build_wall_any_board.ps1 -Board heltec-mesh-pocket-5000-inkhud
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$Board,
    [string]$MeshtasticDir = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) ".meshtastic-upstream")
)

$ErrorActionPreference = "Stop"
$ToolsDir = $PSScriptRoot
$DistDir  = Join-Path (Split-Path -Parent $ToolsDir) "dist"

# 1. Sync latest pictomesh_core (including pm_wall) + overlay (DoodleWallModule) into upstream clone
& (Join-Path $ToolsDir "install_into_meshtastic.ps1") -MeshtasticDir $MeshtasticDir

# 2. Locate PlatformIO Python
$Python = "C:\Users\Brandon\AppData\Local\Programs\Python\Python313\python.exe"
if (-not (Test-Path $Python)) { $Python = "python" }

# 3. Compile target with -DUSE_BLIPHOP_WALL
Push-Location $MeshtasticDir
try {
    $env:PLATFORMIO_BUILD_FLAGS = "-DUSE_BLIPHOP_WALL"
    & $Python -m platformio run -e $Board
    if ($LASTEXITCODE -ne 0) {
        throw "PlatformIO build failed for $Board (exit $LASTEXITCODE)"
    }
} finally {
    Remove-Item Env:PLATFORMIO_BUILD_FLAGS -ErrorAction SilentlyContinue
    Pop-Location
}

# 4. Stage built artifacts into firmware/meshpocket/dist/
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
$BuildOut = Join-Path $MeshtasticDir ".pio\build\$Board"
Get-ChildItem $BuildOut -File | Where-Object { $_.Extension -in @(".uf2", ".bin", ".zip") -and $_.Name -like "firmware-*" } | ForEach-Object {
    $destName = $_.Name -replace '^firmware-', 'bliphop-'
    Copy-Item -Force $_.FullName (Join-Path $DistDir $destName)
    Write-Host "Staged: $(Join-Path $DistDir $destName)" -ForegroundColor Green
}

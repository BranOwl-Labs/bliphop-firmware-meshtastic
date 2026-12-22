<#
.SYNOPSIS
    Builds and pushes BlipHop Meshtastic firmware:
      - Mode 'adb-ota': pushes the nRF52 BLE DFU OTA .zip to an Android phone's
        /sdcard/Download/ folder via ADB (ready for nRF Connect / DFU app).
      - Mode 'uf2': copies the .uf2 image directly to a mounted USB UF2 bootloader drive.

.EXAMPLE
    .\tools\push_firmware.ps1 -Board heltec-mesh-pocket-5000-inkhud -Mode adb-ota
    .\tools\push_firmware.ps1 -Board heltec-mesh-pocket-5000-inkhud -Mode uf2 -SkipBuild
    .\tools\push_firmware.ps1 -Board tracker-t1000-e -Mode adb-ota -Serial <adb-serial>
#>
[CmdletBinding()]
param(
    [ValidateSet("heltec-mesh-pocket-5000-inkhud", "heltec-mesh-pocket-10000-inkhud", "tracker-t1000-e")]
    [string]$Board = "heltec-mesh-pocket-5000-inkhud",

    [ValidateSet("adb-ota", "uf2")]
    [string]$Mode = "adb-ota",

    [string]$Serial = "",

    [string]$Uf2Drive = "",

    [string]$AndroidWorkspace = "c:\Users\Brandon\Projects\pictomesh",

    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"

$ToolsDir = $PSScriptRoot
$FwRoot = (Resolve-Path (Join-Path $ToolsDir "..")).Path
$MeshtasticDir = Join-Path $FwRoot ".meshtastic-upstream"
$BuildOut = Join-Path $MeshtasticDir ".pio\build\$Board"

function Resolve-PythonPath {
    $cand = "C:\Users\Brandon\AppData\Local\Programs\Python\Python313\python.exe"
    if (Test-Path $cand) { return $cand }
    $cmd = Get-Command python -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw "Could not find python.exe with PlatformIO installed."
}

function Resolve-AdbPath {
    if ($AndroidWorkspace) {
        $localProps = Join-Path $AndroidWorkspace "local.properties"
        if (Test-Path $localProps) {
            $sdkLine = Get-Content $localProps | Where-Object { $_ -match '^sdk\.dir=' } | Select-Object -First 1
            if ($sdkLine) {
                $sdkDir = ($sdkLine -replace '^sdk\.dir=', '').Trim() -replace '\\\\', '\' -replace '\\:', ':'
                $candidate = Join-Path $sdkDir "platform-tools\adb.exe"
                if (Test-Path $candidate) { return $candidate }
            }
        }
    }
    $defaultSdk = Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe"
    if (Test-Path $defaultSdk) { return $defaultSdk }

    $cmd = Get-Command adb -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    throw "Could not find adb.exe. Check Android SDK installation or PATH."
}

function Get-ConnectedAdbDevices([string]$AdbExe) {
    $lines = & $AdbExe devices -l 2>&1
    $devices = @()
    foreach ($line in $lines) {
        if ($line -match '^(\S+)\s+device\b(.*)$') {
            $ser = $Matches[1]
            $rest = $Matches[2]
            $model = if ($rest -match 'model:(\S+)') { $Matches[1] } else { $ser }
            $devices += [PSCustomObject]@{
                Serial     = $ser
                Model      = $model
                IsWireless = ($ser -like '*_adb-tls-connect*' -or $ser -match ':\d+$')
            }
        }
    }
    return $devices
}

function Find-Uf2Drives {
    $drives = @()
    foreach ($d in [System.IO.DriveInfo]::GetDrives()) {
        if ($d.DriveType -eq [System.IO.DriveType]::Removable -and $d.IsReady) {
            $infoPath = Join-Path $d.RootDirectory.FullName "INFO_UF2.TXT"
            if (Test-Path $infoPath) {
                $model = ""
                foreach ($line in (Get-Content $infoPath -ErrorAction SilentlyContinue)) {
                    if ($line -match '^Model:\s*(.+)$') { $model = $Matches[1].Trim(); break }
                }
                $drives += [PSCustomObject]@{
                    Root   = $d.RootDirectory.FullName
                    Volume = $d.VolumeLabel
                    Model  = $model
                }
            }
        }
    }
    return $drives
}

# Pre-flight target validation before spending minutes building
$adb = $null
$selectedDevice = $null
$targetUf2Root = $null

if ($Mode -eq "adb-ota") {
    $adb = Resolve-AdbPath
    $devices = @(Get-ConnectedAdbDevices -AdbExe $adb)
    if ($devices.Count -eq 0) {
        throw "No authorized ADB devices connected. Connect your phone via wireless ADB or USB and try again."
    }
    if ([string]::IsNullOrWhiteSpace($Serial)) {
        if ($devices.Count -eq 1) {
            $Serial = $devices[0].Serial
        } else {
            $preferred = $devices | Where-Object { $_.IsWireless -or $_.Model -like '*Pixel*' } | Select-Object -First 1
            if ($preferred) {
                $Serial = $preferred.Serial
            } else {
                $list = ($devices | ForEach-Object { "$($_.Model) ($($_.Serial))" }) -join ", "
                throw "Multiple ADB devices connected ($list). Select a device in BlipHop Push or pass -Serial."
            }
        }
    }
    $selectedDevice = $devices | Where-Object { $_.Serial -eq $Serial } | Select-Object -First 1
    if (-not $selectedDevice) {
        $list = ($devices | ForEach-Object { "$($_.Model) ($($_.Serial))" }) -join ", "
        throw "Requested ADB device '$Serial' is not connected. Available: $list"
    }
    Write-Output "Target phone (ADB): $($selectedDevice.Model) ($($selectedDevice.Serial))"
} else {
    $uf2Drives = @(Find-Uf2Drives)
    if ([string]::IsNullOrWhiteSpace($Uf2Drive)) {
        if ($uf2Drives.Count -eq 0) {
            throw "No USB UF2 bootloader drive detected (missing INFO_UF2.TXT). Connect the pogo/USB cable, double-click RST, and try again."
        }
        if ($uf2Drives.Count -gt 1) {
            $list = ($uf2Drives | ForEach-Object { "$($_.Root) ($($_.Volume))" }) -join ", "
            throw "Multiple UF2 drives detected ($list). Select one in BlipHop Push or pass -Uf2Drive."
        }
        $targetUf2Root = $uf2Drives[0].Root
    } else {
        $norm = $Uf2Drive.TrimEnd('\') + '\'
        $infoFile = Join-Path $norm "INFO_UF2.TXT"
        if (-not (Test-Path $infoFile)) {
            throw "Drive '$norm' does not look like a UF2 bootloader drive (INFO_UF2.TXT not found)."
        }
        $targetUf2Root = $norm
    }
    Write-Output "Target UF2 drive: $targetUf2Root"
}

if (-not $SkipBuild) {
    if (-not (Test-Path (Join-Path $MeshtasticDir "platformio.ini"))) {
        throw "Meshtastic upstream directory not found at '$MeshtasticDir'."
    }
    Write-Output "Syncing bliphop_core & InkHUD overlay into .meshtastic-upstream..."
    & (Join-Path $ToolsDir "install_into_meshtastic.ps1") -MeshtasticDir $MeshtasticDir

    $python = Resolve-PythonPath
    Write-Output "Building PlatformIO target '$Board'..."
    Push-Location $MeshtasticDir
    $prevFlags = $env:PLATFORMIO_BUILD_FLAGS
    try {
        if ($Board -eq "tracker-t1000-e") {
            $env:PLATFORMIO_BUILD_FLAGS = "-DUSE_BLIPHOP_WALL"
        }
        & $python -m platformio run -e $Board
        if ($LASTEXITCODE -ne 0) {
            exit $LASTEXITCODE
        }
    } finally {
        if ($null -eq $prevFlags) {
            Remove-Item Env:PLATFORMIO_BUILD_FLAGS -ErrorAction SilentlyContinue
        } else {
            $env:PLATFORMIO_BUILD_FLAGS = $prevFlags
        }
        Pop-Location
    }
} else {
    Write-Output "Skipping PlatformIO build (-SkipBuild)."
}

if (-not (Test-Path $BuildOut)) {
    throw "Build output directory not found: $BuildOut. Re-run without -SkipBuild."
}

if ($Mode -eq "adb-ota") {
    $otaFile = Get-ChildItem -Path $BuildOut -File -Filter "firmware-*-ota.zip" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $otaFile) {
        $otaFile = Get-ChildItem -Path $BuildOut -File -Filter "firmware-*.zip" -ErrorAction SilentlyContinue |
            Sort-Object LastWriteTime -Descending | Select-Object -First 1
    }
    if (-not $otaFile) {
        throw "No OTA .zip found in $BuildOut. Re-run without -SkipBuild."
    }

    $sizeKb = [Math]::Round($otaFile.Length / 1KB, 1)
    $remoteName = "bliphop-$Board-ota.zip"
    $remotePath = "/sdcard/Download/$remoteName"
    Write-Output "Pushing $($otaFile.Name) ($sizeKb KB) -> $remotePath..."
    & $adb -s $Serial push $otaFile.FullName $remotePath
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }

    # Trigger Android MediaScanner so Files / nRF Connect / DFU sees the updated zip right away
    & $adb -s $Serial shell am broadcast -a android.intent.action.MEDIA_SCANNER_SCAN_FILE -d "file://$remotePath" 2>&1 | Out-Null
    Write-Output "Pushed $remotePath ($sizeKb KB). Open nRF Connect / DFU on your phone to flash over BLE."
} else {
    $uf2File = Get-ChildItem -Path $BuildOut -File -Filter "firmware-*.uf2" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $uf2File) {
        throw "No .uf2 image found in $BuildOut. Re-run without -SkipBuild."
    }

    # Re-verify drive is still mounted right before copy (in case build took ~2 min)
    if (-not (Test-Path (Join-Path $targetUf2Root "INFO_UF2.TXT"))) {
        throw "UF2 drive '$targetUf2Root' disconnected before flashing. Double-click RST and re-run with -SkipBuild."
    }

    $sizeKb = [Math]::Round($uf2File.Length / 1KB, 1)
    $destPath = Join-Path $targetUf2Root $uf2File.Name
    Write-Output "Copying $($uf2File.Name) ($sizeKb KB) -> $targetUf2Root..."
    Copy-Item -Force -Path $uf2File.FullName -Destination $destPath
    Write-Output "Flashed $($uf2File.Name) to $targetUf2Root! The radio will reboot automatically."
}

Write-Output "Done!"

# TwinSignal reproducible production ESP32-C3 build & OTA packaging helper.
# SPDX-License-Identifier: Apache-2.0
#
# Safe unconfigured defaults remain in src/twinsignal_config.h:
#   TWIN_ENABLE_BRAKE_INPUT = false
#   TWIN_BRAKE_ACTIVE_LEVEL = LOW
#
# Production builds explicitly enable GPIO3 brake sampling with the verified
# motorcycle conditioner polarity (0 V released = LOW, ~2.76 V pressed = HIGH):
#   -DTWIN_PRODUCTION_BUILD=1
#   -DTWIN_ENABLE_BRAKE_INPUT=true
#   -DTWIN_BRAKE_ACTIVE_LEVEL=HIGH
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File tools\build_production.ps1
#   powershell -ExecutionPolicy Bypass -File tools\build_production.ps1 -KeyPath D:\Development\TwinSignal-Keystore\twinsignal-ota-private.pem

param(
  [string]$OutputDir = '',
  # Production builds are pinned to the qualified active-HIGH brake interface
  # (TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=HIGH). A LOW request now fails with a
  # clear preflight error instead of an opaque compile-time static_assert.
  [ValidateSet('HIGH')]
  [string]$BrakeActiveLevel = 'HIGH',
  [string]$KeyPath = '',
  [string]$ExtraCppFlags = ''
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
  $OutputDir = Join-Path $repo 'build\production'
}

$arduinoCli = Get-Command arduino-cli -ErrorAction SilentlyContinue
if (-not $arduinoCli) {
  throw 'arduino-cli not found on PATH.'
}

foreach ($forbidden in @('TWIN_ENABLE_BRAKE_INPUT=false', 'TWIN_ENABLE_BRAKE_INPUT=0', 'TWIN_PRODUCTION_BUILD=0', 'TWINSIGNAL_ALLOW_UNSIGNED_OTA=1', 'TWINSIGNAL_ALLOW_OPEN_RESTART=1')) {
  if ($ExtraCppFlags -match [regex]::Escape($forbidden)) {
    throw "Refusing insecure override in ExtraCppFlags: $forbidden"
  }
}

$fqbn = 'esp32:esp32:esp32c3:CDCOnBoot=cdc,CPUFreq=160,FlashSize=4M,PartitionScheme=custom'
$prodFlags = "-DTWIN_PRODUCTION_BUILD=1 -DTWIN_ENABLE_BRAKE_INPUT=true -DTWIN_BRAKE_ACTIVE_LEVEL=$BrakeActiveLevel"
if (-not [string]::IsNullOrWhiteSpace($ExtraCppFlags)) {
  $prodFlags = "$prodFlags $ExtraCppFlags"
}

New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null

Write-Host "==> Compiling TwinSignal production ESP32-C3 image"
Write-Host "    FQBN : $fqbn"
Write-Host "    Flags: $prodFlags"
Write-Host "    Out  : $OutputDir"

& arduino-cli compile `
  --fqbn $fqbn `
  --build-property "compiler.cpp.extra_flags=$prodFlags" `
  --output-dir $OutputDir `
  $repo
if ($LASTEXITCODE -ne 0) {
  throw "arduino-cli compile failed with exit code $LASTEXITCODE"
}

$binPath = Join-Path $OutputDir 'TwinSignal.ino.bin'
if (-not (Test-Path $binPath)) {
  throw "Expected firmware binary missing: $binPath"
}

$bytes = [System.IO.File]::ReadAllBytes($binPath)
$maxPayloadBytes = 0x140000 - 76
if ($bytes.Length -lt 65536 -or $bytes.Length -gt $maxPayloadBytes) {
  throw "Binary size $($bytes.Length) bytes is outside OTA slot bounds [65536, $maxPayloadBytes]."
}

$ascii = [System.Text.Encoding]::ASCII.GetString($bytes)
$expectedMarker = "TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=$BrakeActiveLevel"
$expectedRegex = "TWINSIGNAL_BUILD_CFG:brk_en=1;brk_lvl=$([regex]::Escape($BrakeActiveLevel))(?=[\x00\r\n])"
if ($ascii -notmatch $expectedRegex) {
  throw "Production binary verification FAILED: missing expected marker '$expectedMarker' in $binPath"
}
if ($ascii.Contains('TWINSIGNAL_BUILD_CFG:brk_en=0')) {
  throw "Production binary verification FAILED: binary has brake input disabled."
}

$sha256 = (Get-FileHash -Path $binPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host "==> Verified production binary: $binPath"
Write-Host "    Size  : $($bytes.Length) bytes (max $maxPayloadBytes)"
Write-Host "    Marker: $expectedMarker"
Write-Host "    SHA256: $sha256"

if (-not [string]::IsNullOrWhiteSpace($KeyPath)) {
  $signedPath = Join-Path $OutputDir 'TwinSignal.signed.bin'
  $signScript = Join-Path $repo 'tools\sign_firmware.py'
  Write-Host "==> Signing TSOT OTA package: $signedPath"
  & python $signScript sign --key $KeyPath --input $binPath --output $signedPath
  if ($LASTEXITCODE -ne 0) {
    throw "sign_firmware.py failed with exit code $LASTEXITCODE"
  }
}

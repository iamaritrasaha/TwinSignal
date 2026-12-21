# TwinSignal host-side logic test runner.
# SPDX-License-Identifier: Apache-2.0
#
# Builds the real TwinSignal.ino against the shims in test/host with a host
# compiler and runs the logic test suite, plus LED-count boundary variants and
# invalid-configuration compile-fail checks.
#
# Usage (Windows, from anywhere):
#   powershell -ExecutionPolicy Bypass -File test\run-host-tests.ps1
#
# On Linux/macOS the equivalent manual flow (g++) is documented in README.md.

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$hostDir = Join-Path $repo 'test\host'
$ok = $true

# --- locate MSVC -------------------------------------------------------------
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vcvars = $null
if (Test-Path $vswhere) {
  $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if ($vsPath) { $vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat' }
}
$gpp = Get-Command g++ -ErrorAction SilentlyContinue
if (-not $vcvars -and -not $gpp) { throw 'No C++ compiler found: need MSVC BuildTools (x64) or g++.' }
if ($vcvars) { Write-Host "Compiler: MSVC via $vcvars" } else { Write-Host "Compiler: $($gpp.Source)" }

# Runs a command line inside a temp batch file (avoids nested-quoting issues),
# tees its output to the console, and returns the exit code.
function Invoke-BuildCmd([string]$cmdLine) {
  $bat = Join-Path $env:TEMP "twinsignal_build_$PID.cmd"
  try {
    if ($vcvars) {
      Set-Content -Path $bat -Value "@echo off`r`ncall `"$vcvars`" >nul 2>&1`r`n$cmdLine`r`nexit /b %ERRORLEVEL%`r`n"
    } else {
      Set-Content -Path $bat -Value "@echo off`r`n$cmdLine`r`nexit /b %ERRORLEVEL%`r`n"
    }
    $out = & cmd /c $bat 2>&1
    $code = $LASTEXITCODE
    $out | ForEach-Object { if ($_ -ne $null -and "$_".Trim()) { Write-Host "    $_" } }
    return @{ code = $code; output = ($out -join "`n") }
  } finally {
    Remove-Item -Path $bat -Force -ErrorAction SilentlyContinue
  }
}

function Build-Run([string]$tag, [string[]]$defines) {
  Write-Host "==> build + run: $tag"
  $defArgs = ($defines | ForEach-Object { "/D$_" }) -join ' '
  $exe = Join-Path $hostDir "twinsignal_tests_$tag.exe"
  $obj = Join-Path $hostDir "test_main_$tag.obj"
  $src = Join-Path $hostDir 'test_main.cpp'
  if ($vcvars) {
    $r = Invoke-BuildCmd "cl /nologo /EHsc /std:c++17 /W3 /I `"$hostDir`" $defArgs /Fe:`"$exe`" /Fo:`"$obj`" `"$src`""
    if ($r.code -ne 0 -or -not (Test-Path $exe)) { Write-Host '    build failed'; return 1 }
  } else {
    $r = Invoke-BuildCmd "g++ -std=c++17 -Wall -I `"$hostDir`" $defArgs -o `"$exe`" `"$src`""
    if ($r.code -ne 0 -or -not (Test-Path $exe)) { Write-Host '    build failed'; return 1 }
  }
  $run = & $exe
  $run | ForEach-Object { Write-Host "    $_" }
  return $LASTEXITCODE
}

# --- 1. main suite (default: TWIN_ENABLE_BRAKE_INPUT=false) + brake-enabled ----
if ((Build-Run 'main' @()) -ne 0) { Write-Host 'RESULT: main suite FAILED'; $ok = $false }
if ((Build-Run 'brake_enabled' @('TWIN_ENABLE_BRAKE_INPUT=true')) -ne 0) { Write-Host 'RESULT: brake_enabled suite FAILED'; $ok = $false }
if ((Build-Run 'debug_diag' @('TWINSIGNAL_DEBUG_LIGHTING=1', 'TWIN_ENABLE_BRAKE_INPUT=true')) -ne 0) { Write-Host 'RESULT: debug_diag suite FAILED'; $ok = $false }

# --- 2. LED count boundaries: same suite, different strip sizes ------------------
$boundaryVariants = @(
  @{ tag = 'px12';          defines = @('TWIN_LEFT_PIXELS=12', 'TWIN_RIGHT_PIXELS=12', 'TWIN_ENABLE_BRAKE_INPUT=true') },
  @{ tag = 'px14_22';       defines = @('TWIN_LEFT_PIXELS=14', 'TWIN_RIGHT_PIXELS=22', 'TWIN_ENABLE_BRAKE_INPUT=true') },
  @{ tag = 'px14_22_nobrk'; defines = @('TWIN_LEFT_PIXELS=14', 'TWIN_RIGHT_PIXELS=22') },
  @{ tag = 'px24';          defines = @('TWIN_LEFT_PIXELS=24', 'TWIN_RIGHT_PIXELS=24', 'TWIN_ENABLE_BRAKE_INPUT=true') }
)
foreach ($v in $boundaryVariants) {
  if ((Build-Run $v.tag $v.defines) -ne 0) { Write-Host "RESULT: boundary variant $($v.defines -join ' ') FAILED"; $ok = $false }
}

# --- 3. boot-straight-to-tail + polarity variants --------------------------------
if ((Build-Run 'nostartup' @('TWIN_RUN_STARTUP_ANIMATION=false', 'TWIN_ENABLE_BRAKE_INPUT=true')) -ne 0) {
  Write-Host 'RESULT: no-startup variant FAILED'; $ok = $false
}
if ((Build-Run 'brake_high' @('TWIN_BRAKE_ACTIVE_LEVEL=HIGH', 'TWIN_ENABLE_BRAKE_INPUT=true')) -ne 0) {
  Write-Host 'RESULT: active-HIGH brake variant FAILED'; $ok = $false
}
if ((Build-Run 'production_cfg' @('TWIN_PRODUCTION_BUILD=1', 'TWIN_ENABLE_BRAKE_INPUT=true', 'TWIN_BRAKE_ACTIVE_LEVEL=HIGH')) -ne 0) {
  Write-Host 'RESULT: production config variant FAILED'; $ok = $false
}

# --- 3b. Debug-only startup tools (probe + bench cycler) ------------------------
# These tools must never reach a production image (the static_assert in
# twinsignal_config.h rejects them there), so their behaviour is exercised in a
# dedicated debug variant instead.
if ((Build-Run 'startup_debug_tools' @('TWINSIGNAL_DEBUG_STARTUP_PROBE=1', 'TWINSIGNAL_DEBUG_STARTUP_CYCLE=1', 'TWIN_ENABLE_BRAKE_INPUT=true')) -ne 0) {
  Write-Host 'RESULT: startup debug tools variant FAILED'; $ok = $false
}

# --- Panigale V4-inspired TSAN package validation ------------------------------
Write-Host '==> build + run: Panigale TSAN package decoder test'
$panigaleExe = Join-Path $hostDir 'twinsignal_panigale_package_tests.exe'
$panigaleSrc = Join-Path $repo 'test\test_panigale_package.cpp'
if ($vcvars) {
  $r = Invoke-BuildCmd "cl /nologo /EHsc /std:c++17 /W3 /I `"$hostDir`" /Fe:`"$panigaleExe`" /Fo:`"$hostDir\panigale.obj`" `"$panigaleSrc`""
} else {
  $r = Invoke-BuildCmd "g++ -std=c++17 -Wall -I `"$hostDir`" -o `"$panigaleExe`" `"$panigaleSrc`""
}
if ($r.code -ne 0 -or -not (Test-Path $panigaleExe)) {
  Write-Host 'RESULT: Panigale TSAN package test FAILED (build)'; $ok = $false
} else {
  $run = & $panigaleExe
  $run | ForEach-Object { Write-Host "    $_" }
  if ($LASTEXITCODE -ne 0) { Write-Host 'RESULT: Panigale TSAN package test FAILED'; $ok = $false }
}

# --- 4b. OTA trailer signature-mode policy suite --------------------------------
# Compiles the exact twinsignal_ota_policy.h the firmware uses for TSOT
# packages and asserts both production signed-only (default) and opt-in unsigned builds.
Write-Host '==> build + run: OTA trailer policy suite (production signed-only default)'
$policyExe = Join-Path $hostDir 'twinsignal_ota_policy_tests.exe'
if ($vcvars) {
  $r = Invoke-BuildCmd "cl /nologo /EHsc /std:c++17 /W3 /I `"$hostDir`" /Fe:`"$policyExe`" /Fo:`"$hostDir\ota_policy.obj`" `"$hostDir\test_ota_policy.cpp`""
} else {
  $r = Invoke-BuildCmd "g++ -std=c++17 -Wall -I `"$hostDir`" -o `"$policyExe`" `"$hostDir\test_ota_policy.cpp`""
}
if ($r.code -ne 0 -or -not (Test-Path $policyExe)) {
  Write-Host 'RESULT: OTA trailer policy suite FAILED (build)'; $ok = $false
} else {
  $run = & $policyExe
  $run | ForEach-Object { Write-Host "    $_" }
  if ($LASTEXITCODE -ne 0) { Write-Host 'RESULT: OTA trailer policy suite FAILED'; $ok = $false }
}

Write-Host '==> build + run: OTA trailer policy suite (dev unsigned enabled)'
$policyUnsignedExe = Join-Path $hostDir 'twinsignal_ota_policy_unsigned_tests.exe'
if ($vcvars) {
  $r = Invoke-BuildCmd "cl /nologo /EHsc /std:c++17 /W3 /I `"$hostDir`" /DTWINSIGNAL_ALLOW_UNSIGNED_OTA=1 /Fe:`"$policyUnsignedExe`" /Fo:`"$hostDir\ota_policy_u.obj`" `"$hostDir\test_ota_policy.cpp`""
} else {
  $r = Invoke-BuildCmd "g++ -std=c++17 -Wall -I `"$hostDir`" -DTWINSIGNAL_ALLOW_UNSIGNED_OTA=1 -o `"$policyUnsignedExe`" `"$hostDir\test_ota_policy.cpp`""
}
if ($r.code -ne 0 -or -not (Test-Path $policyUnsignedExe)) {
  Write-Host 'RESULT: OTA trailer policy unsigned suite FAILED (build)'; $ok = $false
} else {
  $run = & $policyUnsignedExe
  $run | ForEach-Object { Write-Host "    $_" }
  if ($LASTEXITCODE -ne 0) { Write-Host 'RESULT: OTA trailer policy unsigned suite FAILED'; $ok = $false }
}

# --- 4c. autonomous animation package, playback, transfer, and access tests -----
Write-Host '==> build + run: autonomous animation engine suite'
$animationExe = Join-Path $hostDir 'twinsignal_animation_tests.exe'
if ($vcvars) {
  $r = Invoke-BuildCmd "cl /nologo /EHsc /std:c++17 /W3 /I `"$hostDir`" /Fe:`"$animationExe`" /Fo:`"$hostDir\animation.obj`" `"$hostDir\test_animation.cpp`""
} else {
  $r = Invoke-BuildCmd "g++ -std=c++17 -Wall -I `"$hostDir`" -o `"$animationExe`" `"$hostDir\test_animation.cpp`""
}
if ($r.code -ne 0 -or -not (Test-Path $animationExe)) {
  Write-Host 'RESULT: autonomous animation suite FAILED (build)'; $ok = $false
} else {
  $run = & $animationExe
  $run | ForEach-Object { Write-Host "    $_" }
  if ($LASTEXITCODE -ne 0) { Write-Host 'RESULT: autonomous animation suite FAILED'; $ok = $false }
}

Write-Host '==> build + run: v3.7 persistent custom TSAN animation suite'
$customAnimExe = Join-Path $hostDir 'twinsignal_custom_animation_tests.exe'
if ($vcvars) {
  $r = Invoke-BuildCmd "cl /nologo /EHsc /std:c++17 /W3 /I `"$hostDir`" /Fe:`"$customAnimExe`" /Fo:`"$hostDir\custom_animation.obj`" `"$hostDir\test_custom_animation.cpp`""
} else {
  $r = Invoke-BuildCmd "g++ -std=c++17 -Wall -I `"$hostDir`" -o `"$customAnimExe`" `"$hostDir\test_custom_animation.cpp`""
}
if ($r.code -ne 0 -or -not (Test-Path $customAnimExe)) {
  Write-Host 'RESULT: v3.7 persistent custom animation suite FAILED (build)'; $ok = $false
} else {
  $run = & $customAnimExe
  $run | ForEach-Object { Write-Host "    $_" }
  if ($LASTEXITCODE -ne 0) { Write-Host 'RESULT: v3.7 persistent custom animation suite FAILED'; $ok = $false }
}

Write-Host '==> build + run: OTA signing build-marker regression suite'
$signTestPy = Join-Path $repo 'test\test_sign_firmware.py'
& python $signTestPy
if ($LASTEXITCODE -ne 0) { Write-Host 'RESULT: OTA signing marker suite FAILED'; $ok = $false }

# --- 5. invalid configuration values: must FAIL to compile ----------------------
# A case only passes when the compiler actually ran and reported an error
# (guards against false passes when the toolchain itself is broken).
$badConfigs = @(
  @{ defines = @('TWIN_LEFT_PIXELS=0');            why = 'zero-pixel strip' },
  @{ defines = @('TWIN_LEFT_PIXELS=10');           why = 'below minimum 12 pixels' },
  @{ defines = @('TWIN_LEFT_PIXELS=13');           why = 'odd pixel count rejected' },
  @{ defines = @('TWIN_LEFT_PIXELS=26');           why = 'above maximum 24 pixels' },
  @{ defines = @('TWIN_RIGHT_PIXELS=0');           why = 'zero-pixel strip' },
  @{ defines = @('TWIN_RIGHT_PIXELS=11');          why = 'below minimum 12 pixels' },
  @{ defines = @('TWIN_RIGHT_PIXELS=15');          why = 'odd pixel count rejected' },
  @{ defines = @('TWIN_RIGHT_PIXELS=25');          why = 'above maximum 24 pixels' },
  @{ defines = @('TWIN_BRIGHTNESS=10');            why = 'below minimum safe brightness' },
  @{ defines = @('TWIN_INDICATOR_ON_MS=2000');     why = 'ON window larger than period' },
  @{ defines = @('TWIN_INDICATOR_ON_MS=0');        why = 'zero ON window' },
  @{ defines = @('TWIN_INDICATOR_FADE_MS=600');    why = 'fade not shorter than ON' },
  @{ defines = @('TWIN_SWEEP_DURATION_MS=1000');   why = 'sweep + fade exceed ON window' },
  @{ defines = @('TWIN_BRAKE_STROBE_STEP_MS=0');   why = 'zero strobe divisor' },
  @{ defines = @('TWIN_INDICATOR_PERIOD_MS=0');    why = 'zero period (modulo by zero)' },
  @{ defines = @('TWIN_COMET_TAIL_FRACTION=0.0f'); why = 'zero comet tail fraction' },
  @{ defines = @('TWIN_PRODUCTION_BUILD=1');       why = 'production build with brake input disabled' },
  @{ defines = @('TWIN_PRODUCTION_BUILD=1', 'TWIN_ENABLE_BRAKE_INPUT=true', 'TWIN_BRAKE_ACTIVE_LEVEL=LOW');
     why = 'production build with inverted brake polarity (must stay HIGH)' }
)
foreach ($case in $badConfigs) {
  Write-Host "==> invalid-config check: $($case.why) [$($case.defines -join ' ')] (compile must fail)"
  $defArgs = ($case.defines | ForEach-Object { "/D$_" }) -join ' '
  $src = Join-Path $hostDir 'test_main.cpp'
  if ($vcvars) {
    $r = Invoke-BuildCmd "cl /nologo /EHsc /std:c++17 /W3 /I `"$hostDir`" $defArgs /c /Fo:`"$hostDir\bad.obj`" `"$src`""
    $rejected = ($r.code -ne 0) -and ($r.output -match 'error')
  } else {
    $r = Invoke-BuildCmd "g++ -std=c++17 -I `"$hostDir`" $defArgs -c -o `"$hostDir\bad.o`" `"$src`""
    $rejected = ($r.code -ne 0) -and ($r.output -match 'error')
  }
  if ($rejected) { Write-Host '    PASS: rejected at compile time' }
  else { Write-Host "    FAIL: not properly rejected (exit=$($r.code)); $($case.why)"; $ok = $false }
}

# --- cleanup (keep the main-suite exe for reference) -----------------------------
Get-ChildItem $hostDir -File -ErrorAction SilentlyContinue |
  Where-Object { $_.Name -match '\.(obj|o)$' -or $_.Name -like 'bad.*' -or ($_.Name -like 'twinsignal_tests_*.exe' -and $_.Name -ne 'twinsignal_tests_main.exe') -or $_.Name -eq 'twinsignal_ota_policy_tests.exe' -or $_.Name -eq 'twinsignal_ota_policy_unsigned_tests.exe' -or $_.Name -eq 'twinsignal_animation_tests.exe' -or $_.Name -eq 'twinsignal_custom_animation_tests.exe' } |
  Remove-Item -Force -ErrorAction SilentlyContinue

if ($ok) {
  Write-Host 'RESULT: ALL HOST TESTS PASSED'
  exit 0
}
else {
  Write-Host 'RESULT: HOST TESTS FAILED'
  exit 1
}

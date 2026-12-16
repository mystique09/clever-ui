param(
  [ValidateSet("all", "studio", "hello")]
  [string]$Target = "all",
  [ValidateSet("d3d11", "wgpu")]
  [string]$Backend = "d3d11"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$clever = $env:CLEVER_BIN
if (-not $clever -or -not (Test-Path $clever)) {
  $cmd = Get-Command clever -ErrorAction SilentlyContinue
  if ($cmd) { $clever = $cmd.Source }
}
if (-not $clever -or -not (Test-Path $clever)) {
  $homeBin = Join-Path $HOME ".clever\bin\clever.exe"
  if (Test-Path $homeBin) { $clever = $homeBin }
}
if (-not $clever -or -not (Test-Path $clever)) {
  Write-Error "Could not locate 'clever' on PATH (or set CLEVER_BIN)."
  exit 1
}

$wgpu = Join-Path $root "vendor\wgpu-native"
$stb = Join-Path $root "vendor\stb"
$hostInc = Join-Path $root "host\include"
$hostSrc = Join-Path $root "host\src"
$build = Join-Path $root "build"
$hostBuild = Join-Path $build "host"
New-Item -ItemType Directory -Force -Path $build, $hostBuild | Out-Null

# Remove obsolete v1 single-file build artifacts if present
foreach ($obsolete in @("clever_ui_demo.exe", "clever_ui.c", "clever_ui.h")) {
  $obsPath = Join-Path $build $obsolete
  if (Test-Path $obsPath) {
    Remove-Item -Force $obsPath
  }
}

$cflags = @("-std=c11", "-O3", "-Wall", "-Wextra", "-Wno-unused-parameter")
$wgpuLib = Join-Path $wgpu "lib\libwgpu_native.dll.a"
$hostLib = Join-Path $build "libclever_ui_host.a"
$entryObj = Join-Path $hostBuild "cui_entry.o"

Write-Host "[1/5] Verify clever_ui library & 26 BV proofs"
& $clever check "$root\src\clever_ui.clvr"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $clever check "$root\src\proofs\laws.clvr"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $clever prove "$root\src\proofs\laws.clvr" -o "$build\clever_ui.proofs.json"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $clever prove "$root\src\proofs\laws.clvr" --verify "$build\clever_ui.proofs.json"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $clever laws "$root\src\proofs\laws.clvr" --vacuity
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[2/5] Build modular C11 host SDK (Backend=$Backend) -> build/libclever_ui_host.a + build/host/cui_entry.o"
$commonUnits = @("cui_atlas", "cui_win32", "cui_capture")
$hostObjs = @()
foreach ($unit in $commonUnits) {
  $cFile = Join-Path $hostSrc "$unit.c"
  $oFile = Join-Path $hostBuild "$unit.o"
  & clang @cflags -I"$hostInc" -I"$hostSrc" -I"$stb" -c "$cFile" -o "$oFile"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  $hostObjs += $oFile
}

if ($Backend -eq "d3d11") {
  $backendC = Join-Path $hostSrc "cui_d3d11.c"
  $backendO = Join-Path $hostBuild "cui_d3d11.o"
  & clang @cflags -I"$hostInc" -I"$hostSrc" -I"$stb" -c "$backendC" -o "$backendO"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  $hostObjs += $backendO
} else {
  $backendC = Join-Path $hostSrc "cui_wgpu.c"
  $backendO = Join-Path $hostBuild "cui_wgpu.o"
  & clang @cflags -I"$hostInc" -I"$hostSrc" -I"$wgpu\include" -I"$stb" -c "$backendC" -o "$backendO"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  $hostObjs += $backendO
}

if (Test-Path $hostLib) { Remove-Item -Force $hostLib }
& llvm-ar rcs "$hostLib" @hostObjs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# Standalone entrypoint object kept outside libclever_ui_host.a for C/C++ embedders
$entryC = Join-Path $hostSrc "cui_entry.c"
& clang @cflags -I"$hostInc" -c "$entryC" -o "$entryObj"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$wgpuDllDest = Join-Path $build "wgpu_native.dll"
if ($Backend -eq "wgpu") {
  Write-Host "[3/5] Stage wgpu_native.dll -> build/wgpu_native.dll"
  Copy-Item "$wgpu\lib\wgpu_native.dll" "$wgpuDllDest" -Force
} else {
  Write-Host "[3/5] Native D3D11 backend: zero external DLLs (removing stale wgpu_native.dll if present)"
  if (Test-Path $wgpuDllDest) {
    Remove-Item -Force $wgpuDllDest
  }
}

if ($Backend -eq "d3d11") {
  $linkLibs = @("-ld3d11", "-ldxgi", "-luser32", "-lgdi32", "-lpsapi", "-lm")
} else {
  $linkLibs = @($wgpuLib, "-luser32", "-lgdi32", "-lpsapi", "-lm")
}

function Build-CleverApp {
  param(
    [string]$StageLabel,
    [string]$AppDir,
    [string]$EntryFile,
    [string]$GenBase,
    [string]$OutExe
  )
  $appBuild = Join-Path $build $GenBase
  New-Item -ItemType Directory -Force -Path $appBuild | Out-Null
  $pkgDir = Join-Path $root $AppDir
  $entryPath = Join-Path $pkgDir "src\$EntryFile"
  $genC = Join-Path $appBuild "$GenBase.c"
  $genH = Join-Path $appBuild "$GenBase.h"
  $exePath = Join-Path $build $OutExe

  Write-Host "$StageLabel Build $OutExe ($AppDir, Backend=$Backend)"
  & $clever check "$entryPath"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  & $clever lock "$pkgDir"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  & $clever c "$entryPath" --caps=host --trap=return -o "$genC"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  & $clever header "$entryPath" --caps=host --trap=return -o "$genH"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

  & clang @cflags -I"$hostInc" -I"$appBuild" `
    "$entryObj" "$genC" "$hostLib" @linkLibs -o "$exePath"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  Write-Host "  -> Built $exePath"
}

if ($Target -eq "all" -or $Target -eq "studio") {
  Build-CleverApp -StageLabel "[4/5]" -AppDir "examples\studio" -EntryFile "studio.clvr" -GenBase "studio" -OutExe "clever_ui_studio.exe"
} else {
  Write-Host "[4/5] Skipped studio target (-Target $Target)"
}

if ($Target -eq "all" -or $Target -eq "hello") {
  Build-CleverApp -StageLabel "[5/5]" -AppDir "examples\hello_counter" -EntryFile "hello_counter.clvr" -GenBase "hello_counter" -OutExe "clever_ui_hello.exe"
} else {
  Write-Host "[5/5] Skipped hello target (-Target $Target)"
}

Write-Host "Build completed successfully (Target=$Target, Backend=$Backend)."

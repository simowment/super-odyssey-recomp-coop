param(
    [string]$GameDir = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path,
    [switch]$NoInstall,
    [switch]$Test
)

$ErrorActionPreference = "Stop"
$Gcc = Get-Command gcc -ErrorAction SilentlyContinue
if (-not $Gcc) {
    throw "MinGW-w64 gcc not found on PATH. Install MinGW-w64 (or MSYS2 UCRT64/MINGW64)."
}

$BuildDir = Join-Path $PSScriptRoot "build"
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

$SrcFiles = @(
    "src/winmm_proxy.c",
    "src/coop_log.c",
    "src/config.c",
    "src/hook.c",
    "src/upnp.c",
    "src/stun.c",
    "src/relay.c",
    "src/net.c",
    "src/game_v141.c",
    "src/ui_imgui.c"
) | ForEach-Object { Join-Path $PSScriptRoot $_ }

$DefFile = Join-Path $PSScriptRoot "src/winmm.def"
$OutDll = Join-Path $BuildDir "winmm.dll"

$WarnFlags = @("-Wall", "-Wextra", "-Wno-cast-function-type", "-Wno-stringop-truncation", "-Wno-format-truncation")
$Libs = @("-lws2_32", "-lwinhttp", "-lole32", "-loleaut32", "-luuid", "-lm")

Write-Host "[build] compiling winmm.dll with $($Gcc.Source)..."
& $Gcc.Source -shared -O2 -D_WIN32_WINNT=0x0A00 @WarnFlags -static-libgcc `
    -I (Join-Path $PSScriptRoot "src") `
    $SrcFiles $DefFile `
    -o $OutDll `
    @Libs

if ($LASTEXITCODE -ne 0) {
    throw "gcc failed with exit code $LASTEXITCODE"
}
Write-Host "[build] built $OutDll"

if ($Test) {
    $TestExe = Join-Path $BuildDir "test_net.exe"
    Write-Host "[test] compiling and running test_net.exe..."
    & $Gcc.Source -O2 -D_WIN32_WINNT=0x0A00 @WarnFlags -static-libgcc `
        -I (Join-Path $PSScriptRoot "src") `
        (Join-Path $PSScriptRoot "tests/test_net.c") `
        (Join-Path $PSScriptRoot "src/net.c") `
        (Join-Path $PSScriptRoot "src/upnp.c") `
        (Join-Path $PSScriptRoot "src/stun.c") `
        (Join-Path $PSScriptRoot "src/relay.c") `
        (Join-Path $PSScriptRoot "src/config.c") `
        (Join-Path $PSScriptRoot "src/coop_log.c") `
        -o $TestExe `
        @Libs
    if ($LASTEXITCODE -ne 0) { throw "test_net build failed" }
    & $TestExe
    if ($LASTEXITCODE -ne 0) { throw "test_net failed" }
}

if (-not $NoInstall) {
    Copy-Item -Force $OutDll (Join-Path $GameDir "winmm.dll")
    $ModDest = Join-Path $GameDir "mods\SkipCutscenes\exefs"
    New-Item -ItemType Directory -Force -Path $ModDest | Out-Null
    Copy-Item -Force (Join-Path $PSScriptRoot "mods\SkipCutscenes\exefs\1.4.1.pchtxt") (Join-Path $ModDest "1.4.1.pchtxt")
    Write-Host "[install] installed winmm.dll and SkipCutscenes mod to $GameDir"
}

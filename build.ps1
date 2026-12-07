param(
    [string]$GameDir = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path,
    [switch]$NoInstall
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
    "src/hook.c",
    "src/game_v141.c",
    "src/ui_imgui.c"
) | ForEach-Object { Join-Path $PSScriptRoot $_ }

$DefFile = Join-Path $PSScriptRoot "src/winmm.def"
$OutDll = Join-Path $BuildDir "winmm.dll"

Write-Host "[build] compiling winmm.dll with $($Gcc.Source)..."
& $Gcc.Source -shared -O2 -Wall -Wextra -Wno-cast-function-type -static-libgcc `
    -I (Join-Path $PSScriptRoot "src") `
    $SrcFiles $DefFile `
    -o $OutDll `
    -lws2_32 -lole32 -loleaut32 -luuid

if ($LASTEXITCODE -ne 0) {
    throw "gcc failed with exit code $LASTEXITCODE"
}
Write-Host "[build] built $OutDll"

if (-not $NoInstall) {
    Copy-Item -Force $OutDll (Join-Path $GameDir "winmm.dll")
    $ModDest = Join-Path $GameDir "mods\SkipCutscenes\exefs"
    New-Item -ItemType Directory -Force -Path $ModDest | Out-Null
    Copy-Item -Force (Join-Path $PSScriptRoot "mods\SkipCutscenes\exefs\1.4.1.pchtxt") (Join-Path $ModDest "1.4.1.pchtxt")
    Write-Host "[install] installed winmm.dll and SkipCutscenes mod to $GameDir"
}

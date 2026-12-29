param(
    [string]$GameDir = "D:\ps4\gintama",
    [switch]$Play
)
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$OutDir = Join-Path $Root "out\gintama-run"
$UserDir = Join-Path $Root "out\gintama-user"
$Exe = Join-Path $Root "out\win-build\gintama.exe"

if (-not (Test-Path $Exe)) {
    throw "gintama.exe not found at $Exe. Build it first with Ninja."
}

New-Item -ItemType Directory -Force -Path $OutDir, $UserDir | Out-Null

$env:PATH = "C:\msys64\clang64\bin;" + $env:PATH
$env:BB_GPU_USER_DIR = $UserDir

if ($Play) {
    if (-not (Test-Path (Join-Path $GameDir "eboot.bin"))) {
        throw "eboot.bin not found in $GameDir"
    }
    $Marker = Join-Path $OutDir "game_dir.txt"
    $CurrentMarker = if (Test-Path $Marker) { (Get-Content $Marker -Raw).Trim() } else { "" }
    if ($CurrentMarker -ne $GameDir -or -not (Test-Path (Join-Path $OutDir "boot-linked.bin"))) {
        Write-Host "Preparing Gintama Rumble image from $GameDir ..."
        python (Join-Path $Root "scripts\prepare.py") $GameDir --out $OutDir
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        python (Join-Path $Root "scripts\link_modules.py") $GameDir --out $OutDir
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        python (Join-Path $Root "scripts\content_profile.py") $GameDir --out $OutDir --sku full
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Set-Content -Path $Marker -Value $GameDir
    }
    if (-not $env:BB_LAYER_MEMORY) { $env:BB_LAYER_MEMORY = "0" }
    $argsList = @(
        (Join-Path $OutDir "boot-linked.bin"),
        "--play",
        "--content-profile", (Join-Path $OutDir "content.bin"),
        "--app0", $GameDir,
        "--user", $UserDir,
        "--timeout", "0"
    )
} else {
    $argsList = @("--launcher", "--app0", $GameDir, "--user", $UserDir)
}

# Note: avoid PowerShell 5.1's Start-Process -RedirectStandardOutput here; it proxies unbuffered
# stdout (_IONBF in src/probe.c) at ~10 ms/line (~76x slower), stalling boot for ~45s.
# Use Save Log in Launcher -> System (or BB_SAVE_LOG=1) for native file logging instead.
$proc = Start-Process -FilePath $Exe `
    -ArgumentList $argsList `
    -WorkingDirectory $Root `
    -NoNewWindow `
    -PassThru

Write-Host "Gintama Rumble running (PID $($proc.Id)) - close the window to exit."
$proc.WaitForExit()
Write-Host "Gintama Rumble exited with code $($proc.ExitCode)."

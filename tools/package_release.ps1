# SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
# SPDX-License-Identifier: GPL-2.0-or-later
# Packages a clean portable Windows x64 release ZIP containing gintama.exe,
# required MSYS2 Clang64 runtime DLLs, prepare scripts, and documentation
# (zero user saves, zero shader caches, zero copyrighted game files).
param(
    [string]$Version = "dev",
    [string]$MsysBin = "C:\msys64\clang64\bin",
    [switch]$SkipPython
)
$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$Exe = Join-Path $Root "out\win-build\gintama.exe"
if (-not (Test-Path $Exe)) {
    throw "gintama.exe not found at $Exe. Build it first with Ninja."
}
$Objdump = Join-Path $MsysBin "llvm-objdump.exe"
if (-not (Test-Path $Objdump)) {
    $Objdump = Join-Path $MsysBin "objdump.exe"
}
if (-not (Test-Path $Objdump)) {
    throw "Neither llvm-objdump.exe nor objdump.exe found in $MsysBin"
}

$ReleaseRoot = Join-Path $Root "out\release"
$StageName = "gintamarecomp-win64-$Version"
$StageDir = Join-Path $ReleaseRoot $StageName
$ZipPath = Join-Path $ReleaseRoot "$StageName.zip"

if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
New-Item -ItemType Directory -Force -Path $StageDir, (Join-Path $StageDir "scripts"), (Join-Path $StageDir "user"), (Join-Path $StageDir "runtime") | Out-Null

Copy-Item $Exe (Join-Path $StageDir "gintama.exe")

# Copy prepare/link Python scripts required on first launch
$ScriptFiles = @(
    "prepare.py", "link_modules.py", "link_libc.py", "content_profile.py",
    "game_check.py", "import_scopes.py", "env_vars.py", "patches.py", "mods.py"
)
foreach ($sf in $ScriptFiles) {
    $src = Join-Path $Root "scripts\$sf"
    if (Test-Path $src) { Copy-Item $src (Join-Path $StageDir "scripts\$sf") }
}

foreach ($doc in @("README.md", "CREDITS.md", "NOTICE", "LICENSE")) {
    $src = Join-Path $Root $doc
    if (Test-Path $src) { Copy-Item $src (Join-Path $StageDir $doc) }
}

# Bundle built-in per-Title-ID mods (e.g. Skip Intro Logos) into user/mods/
$BuiltInMods = Join-Path $Root "packaging\mods"
if (Test-Path $BuiltInMods) {
    Copy-Item -Path $BuiltInMods -Destination (Join-Path $StageDir "user\mods") -Recurse -Force
}

# Bundle official Windows Embeddable Python so end users need zero Python install
$BundledPython = $false
if (-not $SkipPython) {
    $PyVer = "3.12.10"
    $PyUrl = "https://www.python.org/ftp/python/$PyVer/python-$PyVer-embed-amd64.zip"
    $PySha256 = "4ACBED6DD1C744B0376E3B1CF57CE906F9DC9E95E68824584C8099A63025A3C3"
    $CacheDir = Join-Path $Root "out\cache"
    New-Item -ItemType Directory -Force -Path $CacheDir | Out-Null
    $PyZip = Join-Path $CacheDir "python-$PyVer-embed-amd64.zip"
    $NeedDownload = $true
    if (Test-Path $PyZip) {
        $CurHash = (Get-FileHash -Path $PyZip -Algorithm SHA256).Hash
        if ($CurHash -eq $PySha256) {
            $NeedDownload = $false
        } else {
            Remove-Item -Force $PyZip
        }
    }
    if ($NeedDownload) {
        Write-Host "Downloading Python $PyVer embeddable package..."
        Invoke-WebRequest -Uri $PyUrl -OutFile $PyZip -UseBasicParsing
        $CurHash = (Get-FileHash -Path $PyZip -Algorithm SHA256).Hash
        if ($CurHash -ne $PySha256) {
            Remove-Item -Force $PyZip
            throw "Python embeddable SHA256 mismatch: expected $PySha256, got $CurHash"
        }
    }
    $PyStage = Join-Path $StageDir "python"
    New-Item -ItemType Directory -Force -Path $PyStage | Out-Null
    Expand-Archive -Path $PyZip -DestinationPath $PyStage -Force
    # Allow sibling imports inside ../scripts (prepare.py, game_check.py, import_scopes.py, link_libc.py)
    Get-ChildItem -Path $PyStage -Filter "python*._pth" | ForEach-Object {
        $pthText = Get-Content -Path $_.FullName -Raw
        if ($pthText -notmatch '\.\.\\scripts') {
            Add-Content -Path $_.FullName -Value "`n..\scripts"
        }
    }
    $BundledPython = $true
}

# Recursively collect all non-system DLLs needed from $MsysBin
$Visited = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
$Queue = New-Object 'System.Collections.Generic.Queue[string]'
$Queue.Enqueue($Exe)

$CopiedDlls = 0
while ($Queue.Count -gt 0) {
    $Bin = $Queue.Dequeue()
    $Lines = & $Objdump -p $Bin 2>$null
    foreach ($Line in $Lines) {
        if ($Line -match 'DLL Name:\s*(\S+)') {
            $Dll = $Matches[1]
            if (-not $Visited.Add($Dll)) { continue }
            $Candidate = Join-Path $MsysBin $Dll
            if (Test-Path $Candidate) {
                Copy-Item $Candidate (Join-Path $StageDir $Dll)
                $Queue.Enqueue($Candidate)
                $CopiedDlls++
            }
        }
    }
}

Compress-Archive -Path $StageDir -DestinationPath $ZipPath -CompressionLevel Optimal
$ZipSizeMb = [math]::Round((Get-Item $ZipPath).Length / 1MB, 2)
Write-Host "Packaged portable release:"
Write-Host "  Folder: $StageDir ($CopiedDlls DLLs bundled, embeddable Python: $BundledPython)"
Write-Host "  ZIP:    $ZipPath ($ZipSizeMb MB)"

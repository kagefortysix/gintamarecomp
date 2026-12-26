# SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
# SPDX-License-Identifier: GPL-2.0-or-later
# Packages a clean portable Windows x64 release ZIP containing gintama.exe,
# required MSYS2 Clang64 runtime DLLs, prepare scripts, and documentation
# (zero user saves, zero shader caches, zero copyrighted game files).
param(
    [string]$Version = "dev",
    [string]$MsysBin = "C:\msys64\clang64\bin"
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
Write-Host "  Folder: $StageDir ($CopiedDlls DLLs bundled)"
Write-Host "  ZIP:    $ZipPath ($ZipSizeMb MB)"

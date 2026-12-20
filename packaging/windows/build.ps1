# t-code for Windows, built from PowerShell or cmd: packaging\windows\build.cmd [-Dev] [-Yes] [-Jobs N]
# (build.cmd runs this file whatever PowerShell's execution policy is; .\build.ps1 works where scripts
# are allowed).
#
# It needs nothing installed first. What is missing it offers to install, and installs on yes:
#   MSYS2      the compiler, make and GTK (winget install MSYS2.MSYS2, into C:\msys64)
#   packages   MSYS2's packages t-code is built with: the same list as the Windows jobs in
#              .github/workflows (pacman, after an update of MSYS2 itself)
#   Inno Setup the installer's compiler, only without -Dev (winget install JRSoftware.InnoSetup)
# then runs packaging/windows/build.sh in MSYS2's UCRT64 shell, which makes:
#   build\windows\t-code       a folder that runs where it is, its zip and the installer
#   build\windows\t-code-dev   with -Dev: the dev variant, a folder that runs beside an installed t-code
#                              (its own name, settings and plugins); no zip, no installer
#
# -Yes installs what is missing without asking. -Jobs sets how many compilers run at once (default: one
# for each processor). MSYS2 somewhere else than C:\msys64: set MSYS2_ROOT to its folder.
param([switch]$Dev, [switch]$Yes, [int]$Jobs = [Environment]::ProcessorCount)

$ErrorActionPreference = 'Stop'
# The windows jobs' "install:" lists in .github/workflows/ci.yml and packages.yml, and what MSYS2's
# runners have already that a new MSYS2 has not: diffutils (cmp, in the Makefile) and git (the dev
# variant's version names its commit)
$Packages = @(
  'make', 'tar', 'diffutils', 'git',
  'mingw-w64-ucrt-x86_64-gcc', 'mingw-w64-ucrt-x86_64-pkgconf',
  'mingw-w64-ucrt-x86_64-gtk4', 'mingw-w64-ucrt-x86_64-gtksourceview5',
  'mingw-w64-ucrt-x86_64-json-glib', 'mingw-w64-ucrt-x86_64-md4c',
  'mingw-w64-ucrt-x86_64-gettext', 'mingw-w64-ucrt-x86_64-libvterm',
  'mingw-w64-ucrt-x86_64-ripgrep', 'mingw-w64-ucrt-x86_64-go', 'mingw-w64-ucrt-x86_64-rust'
)
$Top = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

# Opened with a double-click on build.cmd (Explorer started its cmd): the window closes at the end, so
# it waits for Enter first, to read what happened
function Test-DoubleClicked {
  try {
    $cmd = Get-CimInstance Win32_Process -Filter "ProcessId=$((Get-CimInstance Win32_Process -Filter "ProcessId=$PID").ParentProcessId)"
    if ($cmd.Name -ne 'cmd.exe') { return $false }
    return (Get-Process -Id $cmd.ParentProcessId -ErrorAction Stop).ProcessName -eq 'explorer'
  } catch { return $false }
}
$DoubleClicked = Test-DoubleClicked

function Exit-Build([int]$Code) {
  if ($DoubleClicked) { Read-Host 'Press Enter to close' | Out-Null }
  exit $Code
}

function Stop-Build([string]$Message) {
  Write-Host "build: $Message" -ForegroundColor Red
  Exit-Build 1
}

function Confirm-Step([string]$Question) {
  if ($Yes) { return $true }
  $answer = Read-Host "$Question [Y/n]"
  return ($answer -eq '' -or $answer -match '^(y|yes|e|evet)$')
}

function Install-WithWinget([string]$Id, [string]$What) {
  if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
    Stop-Build "$What is not installed, and winget is not here to install it. Install App Installer from the Microsoft Store (it brings winget), or $What by hand, then run this again."
  }
  if (-not (Confirm-Step "$What is not installed. Install it now with winget?")) {
    Stop-Build "$What is needed to go on."
  }
  & winget install --id $Id --exact --accept-source-agreements --accept-package-agreements
  if ($LASTEXITCODE -ne 0) { Stop-Build "winget could not install $What (exit code $LASTEXITCODE)." }
}

function Find-Msys2 {
  $places = @()
  if ($env:MSYS2_ROOT) { $places += $env:MSYS2_ROOT }
  $places += 'C:\msys64', "$env:SystemDrive\msys64"
  $uninstall = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*',
               'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*'
  Get-ItemProperty $uninstall -ErrorAction SilentlyContinue |
    Where-Object { $_.DisplayName -like 'MSYS2*' -and $_.InstallLocation } |
    ForEach-Object { $places += $_.InstallLocation }
  foreach ($place in $places) {
    if (Test-Path (Join-Path $place 'usr\bin\bash.exe')) { return $place.TrimEnd('\') }
  }
  return $null
}

# Runs a command in MSYS2's UCRT64 login shell, in the repository's folder; returns its exit code
function Invoke-Msys2([string]$Command) {
  $env:MSYSTEM = 'UCRT64'
  $env:CHERE_INVOKING = '1'
  & (Join-Path $script:Msys2 'usr\bin\bash.exe') -lc $Command | Out-Host
  return $LASTEXITCODE
}

function Find-Iscc {
  $iscc = Get-Command iscc -ErrorAction SilentlyContinue
  if ($iscc) { return $iscc.Source }
  foreach ($dir in "$env:LOCALAPPDATA\Programs\Inno Setup 6", "${env:ProgramFiles(x86)}\Inno Setup 6",
                   "$env:ProgramFiles\Inno Setup 6") {
    if (Test-Path "$dir\ISCC.exe") { return "$dir\ISCC.exe" }
  }
  return $null
}

Set-Location $Top

# 1. MSYS2 -------------------------------------------------------------------------------------------------
$script:Msys2 = Find-Msys2
if (-not $script:Msys2) {
  Install-WithWinget 'MSYS2.MSYS2' 'MSYS2'
  $script:Msys2 = Find-Msys2
  if (-not $script:Msys2) { Stop-Build 'MSYS2 was installed but is not in C:\msys64: set MSYS2_ROOT to its folder.' }
}
Write-Host "MSYS2: $script:Msys2"

# 2. Its packages: pacman -T names the missing ones ------------------------------------------------------
$env:MSYSTEM = 'UCRT64'
$env:CHERE_INVOKING = '1'
$missing = @(& (Join-Path $script:Msys2 'usr\bin\bash.exe') -lc "pacman -T $($Packages -join ' ')" |
             Where-Object { $_ -match '\S' })
if ($missing.Count -gt 0) {
  Write-Host "Missing MSYS2 packages: $($missing -join ', ')"
  if (-not (Confirm-Step 'Update MSYS2 and install them now?')) { Stop-Build 'these packages are needed to build t-code.' }
  # MSYS2 updates itself first, as it wants before an install: its core in a first run (which may end
  # its own shell, so that run's exit code says nothing), the rest in a second
  Invoke-Msys2 'pacman -Syu --noconfirm' | Out-Null
  if ((Invoke-Msys2 'pacman -Syu --noconfirm') -ne 0) { Stop-Build 'updating MSYS2 failed (pacman -Syu).' }
  if ((Invoke-Msys2 "pacman -S --needed --noconfirm $($missing -join ' ')") -ne 0) {
    Stop-Build 'installing the packages failed (pacman -S).'
  }
}

# 3. Inno Setup, for the installer ----------------------------------------------------------------------
if (-not $Dev -and -not (Find-Iscc)) {
  if (Confirm-Step 'Inno Setup is not installed: without it no installer is made, only the folder and the zip. Install it now with winget?') {
    Install-WithWinget 'JRSoftware.InnoSetup' 'Inno Setup'
  }
}

# 4. The build -----------------------------------------------------------------------------------------
$env:JOBS = "$Jobs"
$build = 'packaging/windows/build.sh'
if ($Dev) { $build += ' --dev' }
if ((Invoke-Msys2 $build) -ne 0) { Stop-Build 'the build failed: its messages are above.' }
Exit-Build 0

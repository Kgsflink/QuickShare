# ─────────────────────────────────────────────────────────────────
# QuickShare — Windows Build Script (PowerShell)
# Requirements: CMake, Visual Studio 2019+ or MinGW-w64
# Run: Set-ExecutionPolicy Bypass -Scope Process; .\build_windows.ps1
# ─────────────────────────────────────────────────────────────────

$ErrorActionPreference = "Stop"

function Info   { param($m) Write-Host "[INFO] $m" -ForegroundColor Cyan }
function Success{ param($m) Write-Host "[OK]   $m" -ForegroundColor Green }
function Warn   { param($m) Write-Host "[WARN] $m" -ForegroundColor Yellow }
function Err    { param($m) Write-Host "[ERR]  $m" -ForegroundColor Red; exit 1 }

Write-Host @"
  ██████╗ ██╗   ██╗██╗ ██████╗██╗  ██╗███████╗██╗  ██╗ █████╗ ██████╗ ███████╗
 ██╔═══██╗██║   ██║██║██╔════╝██║ ██╔╝██╔════╝██║  ██║██╔══██╗██╔══██╗██╔════╝
 ██║   ██║██║   ██║██║██║     █████╔╝ ███████╗███████║███████║██████╔╝█████╗
 ╚██████╔╝╚██████╔╝██║╚██████╗██║  ██╗███████║██║  ██║██║  ██║██║  ██║███████╗
  ╚══▀▀═╝  ╚═════╝ ╚═╝ ╚═════╝╚═╝  ╚═╝╚══════╝╚═╝  ╚═╝╚═╝  ╚═╝╚═╝  ╚═╝╚══════╝
"@ -ForegroundColor Cyan
Write-Host "QuickShare v2.0 — Windows Build Script`n" -ForegroundColor White

# ── Check tools ──────────────────────────────────────────────────
Info "Checking for CMake..."
if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    Warn "CMake not found."
    # Try winget
    if (Get-Command winget -ErrorAction SilentlyContinue) {
        Info "Installing CMake via winget..."
        winget install Kitware.CMake --silent
    } elseif (Get-Command choco -ErrorAction SilentlyContinue) {
        Info "Installing CMake via Chocolatey..."
        choco install cmake --installargs 'ADD_CMAKE_TO_PATH=System' -y
    } else {
        Err "Install CMake from https://cmake.org/download/"
    }
}

# Detect compiler
$compiler = $null
if (Get-Command cl -ErrorAction SilentlyContinue) {
    $compiler = "MSVC"
    Success "MSVC compiler found"
} elseif (Get-Command g++ -ErrorAction SilentlyContinue) {
    $compiler = "MinGW"
    Success "MinGW g++ found"
} else {
    Warn "No C++ compiler found."
    if (Get-Command winget -ErrorAction SilentlyContinue) {
        Info "Installing MinGW via winget..."
        winget install MSYS2.MSYS2 --silent
        $env:PATH += ";C:\msys64\mingw64\bin"
    } elseif (Get-Command choco -ErrorAction SilentlyContinue) {
        choco install mingw -y
    } else {
        Err "Install Visual Studio or MinGW from https://winlibs.com"
    }
}

# ── Configure & Build ────────────────────────────────────────────
Info "Creating build directory..."
New-Item -ItemType Directory -Force -Path "build_win" | Out-Null
Set-Location "build_win"

Info "Running CMake..."
if ($compiler -eq "MSVC") {
    cmake .. -DCMAKE_BUILD_TYPE=Release -DQS_BUILD_GUI=ON
    cmake --build . --config Release
    $EXE = "Release\quickshare.exe"
} else {
    cmake .. -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DQS_BUILD_GUI=ON
    cmake --build . -j ([Environment]::ProcessorCount)
    $EXE = "quickshare.exe"
}

if (Test-Path $EXE) {
    Success "Build complete: $((Get-Item $EXE).FullName)"
} else {
    Err "Build failed — $EXE not found"
}

Set-Location ..

# ── Copy to convenient location ──────────────────────────────────
$DestDir = "$env:LOCALAPPDATA\QuickShare"
New-Item -ItemType Directory -Force -Path $DestDir | Out-Null
Copy-Item "build_win\$EXE" "$DestDir\quickshare.exe" -Force
Success "Copied to $DestDir\quickshare.exe"

# ── Add to PATH ───────────────────────────────────────────────────
$userPath = [Environment]::GetEnvironmentVariable("PATH", "User")
if ($userPath -notlike "*QuickShare*") {
    $yn = Read-Host "Add QuickShare to user PATH? [y/N]"
    if ($yn -eq 'y' -or $yn -eq 'Y') {
        [Environment]::SetEnvironmentVariable("PATH", "$userPath;$DestDir", "User")
        Success "Added to PATH (restart terminal)"
    }
}

# ── Desktop shortcut ─────────────────────────────────────────────
$yn = Read-Host "Create desktop shortcut for GUI? [y/N]"
if ($yn -eq 'y' -or $yn -eq 'Y') {
    $WshShell = New-Object -comObject WScript.Shell
    $Shortcut = $WshShell.CreateShortcut("$env:USERPROFILE\Desktop\QuickShare.lnk")
    $Shortcut.TargetPath  = "$DestDir\quickshare.exe"
    $Shortcut.Arguments   = "gui"
    $Shortcut.Description = "QuickShare Secure File Transfer"
    $Shortcut.Save()
    Success "Desktop shortcut created"
}

# ── Metasploit ────────────────────────────────────────────────────
$MsfDir = "$env:USERPROFILE\.msf4\modules\auxiliary\file_transfer"
if (Get-Command msfconsole -ErrorAction SilentlyContinue) {
    Info "Installing Metasploit module..."
    New-Item -ItemType Directory -Force -Path $MsfDir | Out-Null
    Copy-Item "metasploit\quickshare.rb" "$MsfDir\quickshare.rb"
    Success "Metasploit module: $MsfDir\quickshare.rb"
}

Write-Host "`n" -NoNewline
Write-Host "════════════════════════════════════════" -ForegroundColor Green
Write-Host "  QuickShare v2.0 successfully built!   " -ForegroundColor Green
Write-Host "════════════════════════════════════════" -ForegroundColor Green
Write-Host ""
Write-Host "Usage:" -ForegroundColor White
Write-Host "  quickshare send C:\file.pdf" -ForegroundColor Cyan
Write-Host "  quickshare send C:\data.zip --tunnel ngrok" -ForegroundColor Cyan
Write-Host "  quickshare receive ABC-DEF-123456 192.168.1.5 8765" -ForegroundColor Cyan
Write-Host "  quickshare gui   # Windows GUI" -ForegroundColor Cyan
Write-Host ""

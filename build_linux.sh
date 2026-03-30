#!/usr/bin/env bash
# ─────────────────────────────────────────────────────────────────
# QuickShare — Linux Build & Install Script
# Supports: Debian/Ubuntu, Fedora/RHEL, Arch
# Usage: chmod +x build_linux.sh && ./build_linux.sh
# ─────────────────────────────────────────────────────────────────
set -e

RED='\033[31m'; GREEN='\033[32m'; YELLOW='\033[33m'
CYAN='\033[36m'; BOLD='\033[1m'; RESET='\033[0m'

info()    { echo -e "${CYAN}[INFO]${RESET} $*"; }
success() { echo -e "${GREEN}[OK]${RESET}   $*"; }
warn()    { echo -e "${YELLOW}[WARN]${RESET} $*"; }
error()   { echo -e "${RED}[ERR]${RESET}  $*"; exit 1; }

echo -e "${CYAN}${BOLD}"
cat << 'BANNER'
  ██████╗ ██╗   ██╗██╗ ██████╗██╗  ██╗███████╗██╗  ██╗ █████╗ ██████╗ ███████╗
 ██╔═══██╗██║   ██║██║██╔════╝██║ ██╔╝██╔════╝██║  ██║██╔══██╗██╔══██╗██╔════╝
 ██║   ██║██║   ██║██║██║     █████╔╝ ███████╗███████║███████║██████╔╝█████╗  
 ╚██████╔╝╚██████╔╝██║╚██████╗██║  ██╗███████║██║  ██║██║  ██║██║  ██║███████╗
  ╚══▀▀═╝  ╚═════╝ ╚═╝ ╚═════╝╚═╝  ╚═╝╚══════╝╚═╝  ╚═╝╚═╝  ╚═╝╚═╝  ╚═╝╚══════╝
BANNER
echo -e "${RESET}"
echo -e "${BOLD}QuickShare v2.0 — Linux Build Script${RESET}\n"

# Detect package manager
if command -v apt-get &>/dev/null; then
    PKG_MGR="apt-get"
    PKG_INSTALL="sudo apt-get install -y"
    GTK_PKG="libgtk-3-dev"
    QR_PKG="libqrencode-dev"
elif command -v dnf &>/dev/null; then
    PKG_MGR="dnf"
    PKG_INSTALL="sudo dnf install -y"
    GTK_PKG="gtk3-devel"
    QR_PKG="qrencode-devel"
elif command -v pacman &>/dev/null; then
    PKG_MGR="pacman"
    PKG_INSTALL="sudo pacman -S --noconfirm"
    GTK_PKG="gtk3"
    QR_PKG="qrencode"
else
    warn "Unknown package manager. Install dependencies manually."
    PKG_INSTALL=""
fi

# ── Dependencies ─────────────────────────────────────────────────
info "Checking dependencies..."

MISSING=()
command -v cmake  &>/dev/null || MISSING+=("cmake")
command -v g++    &>/dev/null || MISSING+=("g++")
command -v pkg-config &>/dev/null || MISSING+=("pkg-config")

if [ ${#MISSING[@]} -gt 0 ]; then
    warn "Missing: ${MISSING[*]}"
    if [ -n "$PKG_INSTALL" ]; then
        info "Installing missing packages..."
        $PKG_INSTALL "${MISSING[@]}" build-essential
    else
        error "Please install: ${MISSING[*]}"
    fi
fi

# Optional: GTK3
GTK_AVAILABLE=0
if pkg-config --exists gtk+-3.0 2>/dev/null; then
    GTK_AVAILABLE=1
    success "GTK3 found — GUI will be built"
else
    warn "GTK3 not found — CLI only build"
    if [ -n "$PKG_INSTALL" ]; then
        read -p "Install GTK3? [y/N] " yn
        if [[ "$yn" == "y" || "$yn" == "Y" ]]; then
            $PKG_INSTALL "$GTK_PKG" && GTK_AVAILABLE=1
        fi
    fi
fi

# Optional: libqrencode
if ! pkg-config --exists libqrencode 2>/dev/null; then
    warn "libqrencode not found — QR codes will use fallback"
    if [ -n "$PKG_INSTALL" ]; then
        read -p "Install libqrencode? [y/N] " yn
        [[ "$yn" == "y" || "$yn" == "Y" ]] && $PKG_INSTALL "$QR_PKG"
    fi
fi

# ── Build ─────────────────────────────────────────────────────────
info "Configuring build..."
mkdir -p build && cd build

CMAKE_OPTS="-DCMAKE_BUILD_TYPE=Release"
[ $GTK_AVAILABLE -eq 0 ] && CMAKE_OPTS="$CMAKE_OPTS -DQS_ENABLE_GTK=OFF"

cmake .. $CMAKE_OPTS

info "Compiling ($(nproc) cores)..."
make -j$(nproc)

success "Build complete: $(pwd)/quickshare"

# ── Install ───────────────────────────────────────────────────────
cd ..
read -p "Install to /usr/local/bin? [y/N] " yn
if [[ "$yn" == "y" || "$yn" == "Y" ]]; then
    sudo cp build/quickshare /usr/local/bin/quickshare
    sudo chmod +x /usr/local/bin/quickshare
    success "Installed: /usr/local/bin/quickshare"
fi

# ── Metasploit integration ────────────────────────────────────────
MSF_MODULES_DIR="$HOME/.msf4/modules/auxiliary/file_transfer"
if command -v msfconsole &>/dev/null; then
    info "Metasploit detected — installing module..."
    mkdir -p "$MSF_MODULES_DIR"
    cp metasploit/quickshare.rb "$MSF_MODULES_DIR/quickshare.rb"
    success "Metasploit module installed: $MSF_MODULES_DIR/quickshare.rb"
    echo -e "\nIn msfconsole:\n  ${CYAN}use auxiliary/file_transfer/quickshare${RESET}"
else
    warn "Metasploit not found — module not installed (optional)"
    info "To install later: cp metasploit/quickshare.rb ~/.msf4/modules/auxiliary/file_transfer/"
fi

# ── Quick test ────────────────────────────────────────────────────
echo
info "Running quick self-test..."
echo "test data" > /tmp/qs_test.txt
(sleep 3 && ./build/quickshare receive "" 127.0.0.1 8765 --save-dir /tmp/qs_recv_test &)
./build/quickshare send /tmp/qs_test.txt --max-downloads 1 --expire 5 || true
rm -f /tmp/qs_test.txt

echo
echo -e "${GREEN}${BOLD}════════════════════════════════════════${RESET}"
echo -e "${GREEN}${BOLD}  QuickShare v2.0 successfully built!   ${RESET}"
echo -e "${GREEN}${BOLD}════════════════════════════════════════${RESET}"
echo
echo -e "Usage examples:"
echo -e "  ${CYAN}quickshare send myfile.pdf${RESET}"
echo -e "  ${CYAN}quickshare send *.zip --tunnel ngrok${RESET}"
echo -e "  ${CYAN}quickshare receive ABC-DEF-123456 192.168.1.5 8765${RESET}"
echo -e "  ${CYAN}quickshare gui${RESET}  (GTK3 graphical interface)"
echo

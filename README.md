# QuickShare v2.0 — Professional Secure File Transfer Framework

```
  ██████╗ ██╗   ██╗██╗ ██████╗██╗  ██╗███████╗██╗  ██╗ █████╗ ██████╗ ███████╗
 ██╔═══██╗██║   ██║██║██╔════╝██║ ██╔╝██╔════╝██║  ██║██╔══██╗██╔══██╗██╔════╝
 ██║   ██║██║   ██║██║██║     █████╔╝ ███████╗███████║███████║██████╔╝█████╗  
 ╚██████╔╝╚██████╔╝██║╚██████╗██║  ██╗███████║██║  ██║██║  ██║██║  ██║███████╗
  ╚══▀▀═╝  ╚═════╝ ╚═╝ ╚═════╝╚═╝  ╚═╝╚══════╝╚═╝  ╚═╝╚═╝  ╚═╝╚═╝  ╚═╝╚══════╝
```

**Secure P2P File Transfer | SHA-256 | AES-256 | Ngrok | Tor | QR Codes | GUI | CLI | Metasploit**

---

## Features

| Feature | Description |
|---------|-------------|
| 🔐 **Session IDs** | Unique 12-char IDs (`ABC-DEF-GHIJKL`) for each transfer |
| 📱 **QR Codes** | Scan with phone to receive instantly (ANSI + SVG export) |
| 🌍 **Ngrok Tunnel** | Auto-creates internet-accessible URL via ngrok TCP tunnel |
| 🧅 **Tor Hidden Service** | Anonymous `.onion` URL, connects through Tor SOCKS5 |
| 🔒 **Hashing** | SHA-256 / SHA-512 file integrity verification on every transfer |
| 🔑 **Password Protection** | PBKDF2-HMAC-SHA256 (100k iterations) challenge-response auth |
| 📦 **Multi-file** | Transfer multiple files or entire directories in one session |
| ⏸️ **Resume** | Interrupted transfers resume from last byte |
| 💻 **Cross-platform** | Linux (GTK3 GUI) + Windows (Win32 GUI) + CLI everywhere |
| 🎯 **Metasploit Module** | Full Ruby auxiliary module for MSF framework |
| 📊 **Progress Bar** | Real-time speed, ETA, file progress in terminal |
| ⏱️ **Expiry / Max DL** | Auto-stop after N seconds or N downloads |

---

## Quick Start

### Build (Linux)
```bash
chmod +x build_linux.sh
./build_linux.sh
```

### Build (Windows)
```powershell
.\build_windows.ps1
```

### Manual CMake Build
```bash
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

---

## CLI Usage

### Send Files
```bash
# Basic share
quickshare send myfile.pdf

# Multiple files
quickshare send report.pdf photo.jpg data.csv

# With password protection
quickshare send secret.zip --password mypassword

# Via Ngrok (internet-accessible)
quickshare send archive.tar.gz --tunnel ngrok

# Via Tor hidden service
quickshare send sensitive.db --tunnel tor

# With limits
quickshare send file.pdf --max-downloads 3 --expire 3600

# Custom port
quickshare send file.txt --port 9000
```

### Receive Files
```bash
# Basic receive
quickshare receive ABC-DEF-GHIJKL 192.168.1.5 8765

# With password
quickshare receive ABC-DEF-GHIJKL 192.168.1.5 8765 --password mypassword

# Save to specific directory
quickshare receive ABC-DEF-GHIJKL 10.0.0.5 8765 --save-dir ~/Downloads

# Via Tor
quickshare receive ABC-DEF-GHIJKL xyz.onion 80 --via-tor

# Via Ngrok
quickshare receive ABC-DEF-GHIJKL 0.tcp.ngrok.io 12345
```

### GUI Mode
```bash
quickshare gui
```

---

## Metasploit Integration

### Install
```bash
cp metasploit/quickshare.rb ~/.msf4/modules/auxiliary/file_transfer/
msfconsole -q -x "reload_all"
```

### Send from Metasploit
```
msf6 > use auxiliary/file_transfer/quickshare
msf6 auxiliary(quickshare) > set FILES /tmp/loot.tar.gz
msf6 auxiliary(quickshare) > set TUNNEL ngrok
msf6 auxiliary(quickshare) > set PASSWORD secret123
msf6 auxiliary(quickshare) > run
```

### Receive from Metasploit
```
msf6 auxiliary(quickshare) > set ACTION Receive
msf6 auxiliary(quickshare) > set RHOST 192.168.1.5
msf6 auxiliary(quickshare) > set RPORT 8765
msf6 auxiliary(quickshare) > set SESSION_ID ABC-DEF-GHIJKL
msf6 auxiliary(quickshare) > set SAVE_DIR /tmp/received
msf6 auxiliary(quickshare) > run
```

---

## Architecture

```
quickshare/
├── main.cpp                    ← CLI entry point + banner
├── CMakeLists.txt              ← Cross-platform build
├── build_linux.sh              ← Linux auto-build script
├── build_windows.ps1           ← Windows PowerShell build
├── include/
│   ├── quickshare.hpp          ← Core types, enums, constants
│   ├── qs_crypto.hpp           ← SHA-256, PBKDF2, Base64, XOR-AES
│   ├── qs_qrcode.hpp           ← QR code generation (libqrencode wrapper)
│   ├── qs_network.hpp          ← TCP server + client, packet protocol
│   ├── qs_tunnel.hpp           ← Ngrok + Tor hidden service managers
│   ├── qs_session.hpp          ← High-level session orchestrator
│   └── qs_gui.hpp              ← GTK3 (Linux) + Win32 (Windows) GUI
└── metasploit/
    └── quickshare.rb           ← Metasploit auxiliary module (Ruby)
```

---

## Protocol

QuickShare uses a custom binary TCP protocol:

```
Packet Header (22 bytes):
  [11] Magic: "QUICKSHARE2"
  [1]  Type: PacketType enum
  [4]  Length: payload size (big-endian)
  [4]  Seq: sequence number (big-endian)
  [1]  Flags: encrypted=0x01, compressed=0x02
  [1]  Checksum: XOR of all payload bytes

Handshake:
  Server → HELLO (version + session ID)
  Server → AUTH_REQ (16-byte challenge, if password set)
  Client → AUTH_RESP (PBKDF2-SHA256(password, challenge, 1000, 32))
  Server → AUTH_RESP (0x00=ok / 0x01=fail)
  Server → FILE_LIST (name|size|sha256 per line)
  Server → FILE_INFO (per file)
  Client → FILE_ACK or RESUME_REQ (8-byte offset)
  Server → FILE_DATA (64 KB chunks)
  Server → HASH_VERIFY (SHA-256 hex)
  Server → FILE_DONE
```

---

## Security Notes

- **SHA-256 hashing**: Every file is hashed before and after transfer; mismatches are flagged
- **PBKDF2 auth**: Password challenges use 1000 iterations of PBKDF2-HMAC-SHA256
- **No keys stored**: Session keys are ephemeral per-connection
- **Tor mode**: Full anonymity via .onion hidden service; receiver connects via SOCKS5
- **AES-256-GCM**: Encryption stub present; link against OpenSSL for full AES-GCM

---

## Dependencies

| Dependency | Required | Purpose |
|------------|----------|---------|
| C++17 compiler | ✅ Required | Build |
| CMake ≥ 3.16 | ✅ Required | Build system |
| GTK3 | Optional | Linux GUI |
| libqrencode | Optional | Real QR codes |
| ngrok binary | Optional | Internet tunneling |
| tor binary | Optional | Tor hidden service |
| OpenSSL | Optional | Full AES-256-GCM |
| Metasploit | Optional | MSF integration |

### Install optional deps (Ubuntu/Debian)
```bash
sudo apt install libgtk-3-dev libqrencode-dev libssl-dev qrencode tor
snap install ngrok
```

---

## License

MIT License — Free for personal and commercial use.

#pragma once
/*
 * QuickShare - Professional File Sharing Framework
 * Metasploit-compatible module for cross-platform file transfer
 * 
 * Features:
 *  - Send/Receive files via unique Session ID
 *  - QR Code generation for easy sharing
 *  - SHA-256 / AES-256 hashing & encryption
 *  - Ngrok tunnel integration (automatic public URL)
 *  - Tor hidden service support (.onion)
 *  - Cross-platform: Linux & Windows
 *  - GUI (GTK3 on Linux / Win32 on Windows)
 *  - CLI mode
 *  - Chunked transfer with resume
 *  - Multi-file / zip archive
 *  - Password-protected shares
 *  - Transfer history & logging
 */

#ifndef QUICKSHARE_HPP
#define QUICKSHARE_HPP

#include <string>
#include <vector>
#include <map>
#include <functional>
#include <thread>
#include <mutex>
#include <atomic>
#include <memory>
#include <chrono>
#include <cstdint>

// ─────────────────────────────────────────────
// Platform detection
// ─────────────────────────────────────────────
#ifdef _WIN32
  #ifndef QS_WINDOWS
  #define QS_WINDOWS
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #pragma comment(lib, "Ws2_32.lib")
  typedef SOCKET qs_socket_t;
  #define QS_INVALID_SOCKET INVALID_SOCKET
#else
  #ifndef QS_LINUX
  #define QS_LINUX
  #endif
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  typedef int qs_socket_t;
  #define QS_INVALID_SOCKET (-1)
#endif

// ─────────────────────────────────────────────
// Constants
// ─────────────────────────────────────────────
namespace QS {

constexpr int    DEFAULT_PORT       = 8765;
constexpr int    TOR_SOCKS_PORT     = 9050;
constexpr int    CHUNK_SIZE         = 65536;   // 64 KB
constexpr int    MAX_CONNECTIONS    = 50;
constexpr int    SESSION_ID_LEN     = 12;
constexpr int    PASSWORD_HASH_ITER = 100000;
constexpr char   VERSION[]          = "2.0.0";
constexpr char   MAGIC_HEADER[]     = "QUICKSHARE2";

// ─────────────────────────────────────────────
// Enums
// ─────────────────────────────────────────────
enum class TransferMode { SEND, RECEIVE };
enum class TunnelType   { NONE, NGROK, TOR };
enum class HashAlgo     { SHA256, SHA512, MD5 };
enum class EncryptAlgo  { NONE, AES256_GCM, CHACHA20 };
enum class Status {
    IDLE, CONNECTING, HANDSHAKING, TRANSFERRING,
    PAUSED, COMPLETED, FAILED, CANCELLED
};

// ─────────────────────────────────────────────
// Structures
// ─────────────────────────────────────────────
struct FileInfo {
    std::string name;
    std::string path;
    uint64_t    size;
    std::string hash_sha256;
    std::string hash_sha512;
    bool        is_directory;
    std::chrono::system_clock::time_point modified;
};

struct SessionConfig {
    std::string  session_id;          // Unique 12-char ID
    std::string  password;            // Optional password
    bool         password_required = false;
    int          port               = DEFAULT_PORT;
    int          max_downloads      = 0;  // 0 = unlimited
    int          expire_seconds     = 0;  // 0 = no expiry
    TunnelType   tunnel             = TunnelType::NONE;
    EncryptAlgo  encryption         = EncryptAlgo::AES256_GCM;
    HashAlgo     hash_algo          = HashAlgo::SHA256;
    bool         compress           = true;
    bool         resume_support     = true;
    std::string  ngrok_authtoken;
    std::string  tor_hidden_service_dir;
};

struct TransferProgress {
    std::string  session_id;
    std::string  filename;
    uint64_t     total_bytes;
    uint64_t     transferred_bytes;
    double       speed_bps;
    double       eta_seconds;
    Status       status;
    int          download_count;
    std::string  peer_address;
};

struct TunnelInfo {
    TunnelType  type;
    std::string public_url;
    std::string onion_address;
    int         local_port;
    bool        active;
};

// ─────────────────────────────────────────────
// Callback types
// ─────────────────────────────────────────────
using ProgressCallback  = std::function<void(const TransferProgress&)>;
using CompletionCallback= std::function<void(const std::string& session_id, bool success, const std::string& msg)>;
using LogCallback       = std::function<void(const std::string& level, const std::string& msg)>;

} // namespace QS

#endif // QUICKSHARE_HPP

/*
 * QuickShare — Network Transport Layer
 * TCP server + client with chunked file transfer protocol
 * Supports resume, multi-file, password auth, AES encryption
 */

#pragma once
#ifndef QS_NETWORK_HPP
#define QS_NETWORK_HPP

#include "quickshare.hpp"
#include "qs_crypto.hpp"
#include <cstring>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <random>
#include <chrono>
#include <sstream>
#include <algorithm>
#include <functional>
#include <thread>
#include <map>
#include <mutex>
#include <atomic>

#ifdef QS_WINDOWS
  #include <windows.h>
  #define sleep_ms(x) Sleep(x)
  #define close_socket closesocket
#else
  #include <poll.h>
  #include <fcntl.h>
  #include <netdb.h>
  #include <endian.h>
  #define sleep_ms(x) usleep((x)*1000)
  #define close_socket close
#endif

namespace QS {
namespace Net {

// ──────────────────────────────────────────────
// Protocol Packet Types
// ──────────────────────────────────────────────
enum class PacketType : uint8_t {
    HELLO        = 0x01,
    AUTH_REQ     = 0x02,
    AUTH_RESP    = 0x03,
    FILE_INFO    = 0x04,
    FILE_DATA    = 0x05,
    FILE_ACK     = 0x06,
    FILE_DONE    = 0x07,
    FILE_LIST    = 0x08,
    RESUME_REQ   = 0x09,
    HASH_VERIFY  = 0x0A,
    ERROR_MSG    = 0x0B,
    PING         = 0x0C,
    PONG         = 0x0D,
    CLOSE        = 0x0E,
};

#pragma pack(push, 1)
struct PacketHeader {
    char     magic[11];     // "QUICKSHARE2"
    uint8_t  type;
    uint32_t length;        // payload length (big-endian)
    uint32_t seq;           // sequence number
    uint8_t  flags;         // encrypted=0x01, compressed=0x02
    uint8_t  checksum;      // simple XOR of payload
};
#pragma pack(pop)

constexpr size_t HDR_SIZE = sizeof(PacketHeader);

// ──────────────────────────────────────────────
// Socket helpers
// ──────────────────────────────────────────────
inline bool socket_init() {
#ifdef QS_WINDOWS
    WSADATA wsa; return WSAStartup(MAKEWORD(2,2), &wsa) == 0;
#else
    return true;
#endif
}

inline void socket_cleanup() {
#ifdef QS_WINDOWS
    WSACleanup();
#endif
}

inline qs_socket_t make_server_socket(int port) {
    qs_socket_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == QS_INVALID_SOCKET) return QS_INVALID_SOCKET;
    int opt = 1;
#ifdef QS_WINDOWS
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char*)&opt, sizeof(opt));
#else
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#endif
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons((uint16_t)port);
    if (bind(s, (sockaddr*)&addr, sizeof(addr)) < 0 ||
        listen(s, QS::MAX_CONNECTIONS) < 0) {
        close_socket(s); return QS_INVALID_SOCKET;
    }
    return s;
}

inline qs_socket_t connect_to(const std::string& host, int port,
                               int timeout_sec = 10) {
    qs_socket_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == QS_INVALID_SOCKET) return QS_INVALID_SOCKET;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((uint16_t)port);
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) <= 0) {
        // Try DNS
        struct addrinfo hints{}, *res;
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0) {
            close_socket(s); return QS_INVALID_SOCKET;
        }
        addr.sin_addr = ((sockaddr_in*)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    // Set non-blocking for timeout
#ifdef QS_LINUX
    fcntl(s, F_SETFL, O_NONBLOCK);
#endif
    connect(s, (sockaddr*)&addr, sizeof(addr));

    // Wait for connect with poll
#ifdef QS_LINUX
    struct pollfd pfd{ s, POLLOUT, 0 };
    poll(&pfd, 1, timeout_sec * 1000);
    int err = 0; socklen_t len = sizeof(err);
    getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len);
    if (err) { close_socket(s); return QS_INVALID_SOCKET; }
    // Set back to blocking
    int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, flags & ~O_NONBLOCK);
#endif
    return s;
}

// ──────────────────────────────────────────────
// Packet send/receive
// ──────────────────────────────────────────────
inline bool send_all(qs_socket_t s, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, (const char*)(data + sent), (int)(len - sent), 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

inline bool recv_all(qs_socket_t s, uint8_t* data, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(s, (char*)(data + got), (int)(len - got), 0);
        if (n <= 0) return false;
        got += n;
    }
    return true;
}

inline bool send_packet(qs_socket_t s, PacketType type,
                        const std::vector<uint8_t>& payload, uint32_t seq = 0) {
    PacketHeader hdr{};
    memcpy(hdr.magic, MAGIC_HEADER, 11);
    hdr.type   = (uint8_t)type;
    hdr.length = htonl((uint32_t)payload.size());
    hdr.seq    = htonl(seq);
    hdr.flags  = 0;
    uint8_t ck = 0;
    for (auto b : payload) ck ^= b;
    hdr.checksum = ck;

    if (!send_all(s, (uint8_t*)&hdr, HDR_SIZE)) return false;
    if (!payload.empty() && !send_all(s, payload.data(), payload.size())) return false;
    return true;
}

inline bool recv_packet(qs_socket_t s, PacketType& type,
                        std::vector<uint8_t>& payload, uint32_t& seq) {
    PacketHeader hdr{};
    if (!recv_all(s, (uint8_t*)&hdr, HDR_SIZE)) return false;
    if (memcmp(hdr.magic, MAGIC_HEADER, 11) != 0) return false;
    type = (PacketType)hdr.type;
    seq  = ntohl(hdr.seq);
    uint32_t len = ntohl(hdr.length);
    payload.resize(len);
    if (len > 0 && !recv_all(s, payload.data(), len)) return false;
    return true;
}

inline std::string pack_string(const std::string& s) {
    uint32_t len = htonl((uint32_t)s.size());
    std::string out(4 + s.size(), '\0');
    memcpy(out.data(), &len, 4);
    memcpy(out.data()+4, s.data(), s.size());
    return out;
}

inline std::string unpack_string(const uint8_t* data, size_t& offset) {
    uint32_t len;
    memcpy(&len, data + offset, 4);
    len = ntohl(len);
    offset += 4;
    std::string s(data+offset, data+offset+len);
    offset += len;
    return s;
}

// ──────────────────────────────────────────────
// FileTransfer Server
// ──────────────────────────────────────────────
class Server {
public:
    qs_socket_t    sock_    = QS_INVALID_SOCKET;
    SessionConfig  cfg_;
    std::atomic<bool> running_{false};
    std::mutex     mtx_;
    std::vector<FileInfo> files_;
    ProgressCallback  on_progress_;
    CompletionCallback on_complete_;
    LogCallback       on_log_;
    std::atomic<int>  download_count_{0};
    std::string       local_ip_;
    int               actual_port_ = 0;

    bool start(const SessionConfig& cfg, const std::vector<FileInfo>& files) {
        cfg_   = cfg;
        files_ = files;
        socket_init();
        sock_ = make_server_socket(cfg.port);
        if (sock_ == QS_INVALID_SOCKET) {
            log("ERROR", "Cannot bind port " + std::to_string(cfg.port));
            return false;
        }
        actual_port_ = cfg.port;
        running_ = true;

        // Detect local IP
        local_ip_ = get_local_ip();
        log("INFO", "Server started on " + local_ip_ + ":" + std::to_string(actual_port_));
        log("INFO", "Session ID: " + cfg.session_id);

        std::thread([this]{ accept_loop(); }).detach();
        return true;
    }

    void stop() {
        running_ = false;
        if (sock_ != QS_INVALID_SOCKET) {
            close_socket(sock_);
            sock_ = QS_INVALID_SOCKET;
        }
        socket_cleanup();
    }

    std::string get_local_ip() {
        // Use UDP connect trick to get outbound IP
        qs_socket_t tmp = socket(AF_INET, SOCK_DGRAM, 0);
        if (tmp == QS_INVALID_SOCKET) return "127.0.0.1";
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &addr.sin_addr);
        connect(tmp, (sockaddr*)&addr, sizeof(addr));
        sockaddr_in local{}; socklen_t len = sizeof(local);
        getsockname(tmp, (sockaddr*)&local, &len);
        close_socket(tmp);
        char buf[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &local.sin_addr, buf, sizeof(buf));
        return buf;
    }

private:
    void log(const std::string& level, const std::string& msg) {
        if (on_log_) on_log_(level, msg);
        else std::cout << "[" << level << "] " << msg << "\n";
    }

    void accept_loop() {
        while (running_) {
            sockaddr_in caddr{}; socklen_t clen = sizeof(caddr);
            qs_socket_t client = accept(sock_, (sockaddr*)&caddr, &clen);
            if (client == QS_INVALID_SOCKET) break;

            // Check max downloads
            if (cfg_.max_downloads > 0 && download_count_ >= cfg_.max_downloads) {
                std::vector<uint8_t> payload = {0x01};
                send_packet(client, PacketType::ERROR_MSG, payload);
                close_socket(client);
                continue;
            }

            char peer_ip[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &caddr.sin_addr, peer_ip, sizeof(peer_ip));
            std::string peer = peer_ip;
            log("INFO", "Connection from " + peer);

            std::thread([this, client, peer]{ handle_client(client, peer); }).detach();
        }
    }

    void handle_client(qs_socket_t client, const std::string& peer) {
        // Handshake
        {
            std::string hello = std::string("QUICKSHARE/") + VERSION + "|" + cfg_.session_id;
            std::vector<uint8_t> payload(hello.begin(), hello.end());
            if (!send_packet(client, PacketType::HELLO, payload)) {
                close_socket(client); return;
            }
        }

        // Auth if required
        if (cfg_.password_required) {
            // Send challenge
            auto challenge = Crypto::random_bytes(16);
            if (!send_packet(client, PacketType::AUTH_REQ, challenge)) {
                close_socket(client); return;
            }
            // Receive response
            PacketType t; std::vector<uint8_t> resp; uint32_t seq;
            if (!recv_packet(client, t, resp, seq) || t != PacketType::AUTH_RESP) {
                close_socket(client); return;
            }
            // Verify PBKDF2(password, challenge) == resp
            auto expected = Crypto::pbkdf2_sha256(cfg_.password,
                                challenge, 1000, 32);
            bool ok = (resp.size() == 32 &&
                       memcmp(resp.data(), expected.data(), 32) == 0);
            std::vector<uint8_t> result = { ok ? (uint8_t)0x00 : (uint8_t)0x01 };
            send_packet(client, PacketType::AUTH_RESP, result);
            if (!ok) {
                log("WARN", "Auth failed from " + peer);
                close_socket(client); return;
            }
            log("INFO", "Auth OK from " + peer);
        }

        // Send file list
        {
            std::string list_str;
            for (auto& f : files_) {
                list_str += f.name + "|" + std::to_string(f.size) +
                            "|" + f.hash_sha256 + "\n";
            }
            std::vector<uint8_t> payload(list_str.begin(), list_str.end());
            send_packet(client, PacketType::FILE_LIST, payload);
        }

        // Transfer each file
        uint32_t seq = 0;
        for (auto& fi : files_) {
            send_file(client, fi, peer, seq);
        }

        // Done
        send_packet(client, PacketType::FILE_DONE, {});
        download_count_++;
        log("INFO", "Transfer complete to " + peer);
        if (on_complete_) on_complete_(cfg_.session_id, true, "Transfer complete");
        close_socket(client);
    }

    void send_file(qs_socket_t client, const FileInfo& fi,
                   const std::string& peer, uint32_t& seq) {
        // Check for resume offset
        uint64_t offset = 0;
        {
            PacketType t; std::vector<uint8_t> resume_data; uint32_t s;
            // Send file info
            std::string info = fi.name + "|" + std::to_string(fi.size) + "|" + fi.hash_sha256;
            std::vector<uint8_t> payload(info.begin(), info.end());
            send_packet(client, PacketType::FILE_INFO, payload, seq++);

            // Wait for resume/ack
            if (recv_packet(client, t, resume_data, s)) {
                if (t == PacketType::RESUME_REQ && resume_data.size() == 8) {
                    memcpy(&offset, resume_data.data(), 8);
                    offset = be64toh(offset);
                    log("INFO", "Resume requested at offset " + std::to_string(offset));
                }
            }
        }

        std::ifstream ifs(fi.path, std::ios::binary);
        if (!ifs) { log("ERROR", "Cannot open " + fi.path); return; }
        if (offset > 0) ifs.seekg(offset);

        std::vector<uint8_t> chunk(CHUNK_SIZE);
        uint64_t sent     = offset;
        auto     start_t  = std::chrono::steady_clock::now();

        while (sent < fi.size) {
            size_t to_read = std::min((uint64_t)CHUNK_SIZE, fi.size - sent);
            ifs.read((char*)chunk.data(), to_read);
            size_t n = ifs.gcount();
            if (n == 0) break;
            chunk.resize(n);

            if (!send_packet(client, PacketType::FILE_DATA, chunk, seq++)) break;
            sent += n;
            chunk.resize(CHUNK_SIZE);

            // Progress callback
            if (on_progress_) {
                auto now = std::chrono::steady_clock::now();
                double elapsed = std::chrono::duration<double>(now - start_t).count();
                TransferProgress prog;
                prog.session_id        = cfg_.session_id;
                prog.filename          = fi.name;
                prog.total_bytes       = fi.size;
                prog.transferred_bytes = sent;
                prog.speed_bps         = elapsed > 0 ? (sent - offset) / elapsed : 0;
                prog.eta_seconds       = prog.speed_bps > 0 ?
                    (fi.size - sent) / prog.speed_bps : 0;
                prog.status            = Status::TRANSFERRING;
                prog.peer_address      = peer;
                on_progress_(prog);
            }
        }

        // Send hash for verification
        std::vector<uint8_t> hash(fi.hash_sha256.begin(), fi.hash_sha256.end());
        send_packet(client, PacketType::HASH_VERIFY, hash, seq++);
    }
};

// ──────────────────────────────────────────────
// FileTransfer Client
// ──────────────────────────────────────────────
class Client {
public:
    ProgressCallback   on_progress_;
    CompletionCallback on_complete_;
    LogCallback        on_log_;

    bool receive(const std::string& host, int port,
                 const std::string& save_dir,
                 const std::string& password = "",
                 const std::string& session_id = "") {
        socket_init();
        log("INFO", "Connecting to " + host + ":" + std::to_string(port));

        qs_socket_t s = connect_to(host, port, 15);
        if (s == QS_INVALID_SOCKET) {
            log("ERROR", "Connection failed"); return false;
        }
        log("INFO", "Connected");

        // Receive HELLO
        {
            PacketType t; std::vector<uint8_t> payload; uint32_t seq;
            if (!recv_packet(s, t, payload, seq) || t != PacketType::HELLO) {
                close_socket(s); return false;
            }
            std::string hello(payload.begin(), payload.end());
            log("INFO", "Server: " + hello);

            // Verify session ID if provided
            if (!session_id.empty()) {
                auto pos = hello.find('|');
                if (pos != std::string::npos) {
                    std::string sid = hello.substr(pos+1);
                    if (sid != session_id) {
                        log("ERROR", "Session ID mismatch");
                        close_socket(s); return false;
                    }
                }
            }
        }

        // Auth / File list reception
        // The server may send either AUTH_REQ (if password set) or FILE_LIST (if not)
        // We use a timeout to handle both cases
        std::vector<FileInfo> remote_files;
        bool got_file_list = false;
        {
            PacketType t; std::vector<uint8_t> pkt_payload; uint32_t seq;

#ifdef QS_LINUX
            { struct timeval tv = {2, 0}; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); }
#endif
            if (!recv_packet(s, t, pkt_payload, seq)) {
                log("ERROR", "Failed to receive initial packet");
#ifdef QS_LINUX
                { struct timeval tv = {0, 0}; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); }
#endif
                close_socket(s); return false;
            }
#ifdef QS_LINUX
            { struct timeval tv = {0, 0}; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); }
#endif

            if (t == PacketType::AUTH_REQ) {
                // Server requires auth
                auto response = Crypto::pbkdf2_sha256(password, pkt_payload, 1000, 32);
                std::vector<uint8_t> resp(response.begin(), response.end());
                send_packet(s, PacketType::AUTH_RESP, resp);

                // Check auth result
                std::vector<uint8_t> result; uint32_t rs;
                if (!recv_packet(s, t, result, rs) || result.empty() || result[0] != 0x00) {
                    log("ERROR", "Authentication failed");
                    close_socket(s); return false;
                }
                log("INFO", "Authenticated successfully");

                // Now receive FILE_LIST
                if (!recv_packet(s, t, pkt_payload, seq) || t != PacketType::FILE_LIST) {
                    log("ERROR", "Expected FILE_LIST after auth");
                    close_socket(s); return false;
                }
                // Fall through to parse FILE_LIST
            }

            if (t == PacketType::FILE_LIST) {
                std::string list(pkt_payload.begin(), pkt_payload.end());
                std::istringstream ss(list);
                std::string line;
                while (std::getline(ss, line)) {
                    if (line.empty()) continue;
                    auto p1 = line.find('|'); auto p2 = line.rfind('|');
                    if (p1 == std::string::npos) continue;
                    FileInfo fi;
                    fi.name       = line.substr(0, p1);
                    fi.size       = std::stoull(line.substr(p1+1, p2-p1-1));
                    fi.hash_sha256= line.substr(p2+1);
                    remote_files.push_back(fi);
                    log("INFO", "Remote file: " + fi.name +
                        " (" + std::to_string(fi.size) + " bytes)");
                }
                got_file_list = true;
            } else if (t == PacketType::ERROR_MSG) {
                log("ERROR", "Server returned error");
                close_socket(s); return false;
            }
        }

        if (!got_file_list) {
            log("ERROR", "Did not receive file list");
            close_socket(s); return false;
        }

        // Receive files
        std::filesystem::create_directories(save_dir);
        bool all_ok = true;

        while (true) {
            PacketType t; std::vector<uint8_t> payload; uint32_t seq;
            if (!recv_packet(s, t, payload, seq)) break;

            if (t == PacketType::FILE_DONE) { log("INFO", "All files received"); break; }
            if (t == PacketType::ERROR_MSG) { log("ERROR", "Server error"); all_ok = false; break; }
            if (t == PacketType::FILE_INFO) {
                std::string info(payload.begin(), payload.end());
                auto p1 = info.find('|'), p2 = info.rfind('|');
                std::string fname    = info.substr(0, p1);
                uint64_t   fsize    = std::stoull(info.substr(p1+1, p2-p1-1));
                std::string fhash   = info.substr(p2+1);

                std::string fpath = save_dir + "/" + fname;
                uint64_t offset = 0;

                // Check for existing partial file (resume)
                if (std::filesystem::exists(fpath)) {
                    offset = std::filesystem::file_size(fpath);
                    log("INFO", "Resuming " + fname + " from " + std::to_string(offset));
                    uint64_t be_off = htobe64(offset);
                    std::vector<uint8_t> rv(8);
                    memcpy(rv.data(), &be_off, 8);
                    send_packet(s, PacketType::RESUME_REQ, rv);
                } else {
                    send_packet(s, PacketType::FILE_ACK, {});
                }

                std::ofstream ofs(fpath, std::ios::binary | (offset>0?std::ios::app:std::ios::out));
                if (!ofs) { log("ERROR", "Cannot write " + fpath); all_ok = false; continue; }

                uint64_t received = offset;
                auto start_t = std::chrono::steady_clock::now();

                // Receive chunks
                while (received < fsize) {
                    PacketType dt; std::vector<uint8_t> chunk; uint32_t ds;
                    if (!recv_packet(s, dt, chunk, ds)) break;
                    if (dt == PacketType::HASH_VERIFY) {
                        // Verify
                        std::string recv_hash(chunk.begin(), chunk.end());
                        std::string actual_hash = Crypto::SHA256::file_hash(fpath);
                        if (actual_hash == recv_hash) {
                            log("INFO", "Hash verified ✓ " + fname);
                        } else {
                            log("WARN", "Hash mismatch! File may be corrupt: " + fname);
                            all_ok = false;
                        }
                        break;
                    }
                    if (dt != PacketType::FILE_DATA) break;
                    ofs.write((char*)chunk.data(), chunk.size());
                    received += chunk.size();

                    if (on_progress_) {
                        auto now = std::chrono::steady_clock::now();
                        double elapsed = std::chrono::duration<double>(now-start_t).count();
                        TransferProgress prog;
                        prog.filename          = fname;
                        prog.total_bytes       = fsize;
                        prog.transferred_bytes = received;
                        prog.speed_bps         = elapsed>0?(received-offset)/elapsed:0;
                        prog.eta_seconds       = prog.speed_bps>0?(fsize-received)/prog.speed_bps:0;
                        prog.status            = Status::TRANSFERRING;
                        on_progress_(prog);
                    }
                }
                ofs.close();
                log("INFO", "Saved: " + fpath);
            }
        }

        close_socket(s);
        socket_cleanup();
        if (on_complete_) on_complete_("", all_ok, all_ok?"Success":"Partial/Failed");
        return all_ok;
    }

private:
    void log(const std::string& level, const std::string& msg) {
        if (on_log_) on_log_(level, msg);
        else std::cout << "[" << level << "] " << msg << "\n";
    }
};

} // namespace Net
} // namespace QS

#endif // QS_NETWORK_HPP

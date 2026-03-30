/*
 * QuickShare — Session Manager
 * High-level API that orchestrates server, crypto, QR, tunnels
 */

#pragma once
#ifndef QS_SESSION_HPP
#define QS_SESSION_HPP

#include "quickshare.hpp"
#include "qs_crypto.hpp"
#include "qs_network.hpp"
#include "qs_qrcode.hpp"
#include "qs_tunnel.hpp"

#include <filesystem>
#include <random>
#include <iomanip>
#include <sstream>
#include <fstream>
#include <iostream>
#include <chrono>

namespace QS {

// ──────────────────────────────────────────────
// Session ID generator
// ──────────────────────────────────────────────
inline std::string generate_session_id() {
    static const char CHARS[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    auto rnd = Crypto::random_bytes(SESSION_ID_LEN);
    std::string id(SESSION_ID_LEN, ' ');
    for (int i = 0; i < SESSION_ID_LEN; i++)
        id[i] = CHARS[rnd[i] % (sizeof(CHARS)-1)];
    // Format as XXX-XXX-XXXXXX
    return id.substr(0,3)+"-"+id.substr(3,3)+"-"+id.substr(6);
}

// ──────────────────────────────────────────────
// Transfer History
// ──────────────────────────────────────────────
struct HistoryEntry {
    std::string   session_id;
    std::string   files;
    std::string   peer;
    bool          sent;   // true=sent, false=received
    bool          ok;
    std::chrono::system_clock::time_point timestamp;
    uint64_t      bytes;
};

// ──────────────────────────────────────────────
// QuickShare Main API
// ──────────────────────────────────────────────
class QuickShare {
public:
    ProgressCallback   on_progress_;
    CompletionCallback on_complete_;
    LogCallback        on_log_;

    std::vector<HistoryEntry> history;

    // ── Share files ──────────────────────────────
    SessionConfig share(const std::vector<std::string>& file_paths,
                        const SessionConfig& cfg_in = {}) {
        SessionConfig cfg = cfg_in;
        if (cfg.session_id.empty())
            cfg.session_id = generate_session_id();

        // Build file list with hashes
        std::vector<FileInfo> files;
        for (auto& path : file_paths) {
            if (!std::filesystem::exists(path)) {
                log("WARN", "File not found: " + path);
                continue;
            }
            FileInfo fi;
            fi.path         = path;
            fi.name         = std::filesystem::path(path).filename().string();
            fi.size         = std::filesystem::file_size(path);
            fi.is_directory = std::filesystem::is_directory(path);
            log("INFO", "Hashing " + fi.name + "...");
            fi.hash_sha256  = Crypto::SHA256::file_hash(path);
            log("INFO", "  SHA-256: " + fi.hash_sha256);
            files.push_back(fi);
        }

        if (files.empty()) {
            log("ERROR", "No valid files to share");
            return cfg;
        }

        // Start server
        server_ = std::make_unique<Net::Server>();
        server_->on_progress_ = on_progress_;
        server_->on_complete_ = on_complete_;
        server_->on_log_      = on_log_;

        if (!server_->start(cfg, files)) {
            log("ERROR", "Failed to start server");
            return cfg;
        }

        int port = server_->actual_port_;
        std::string local_ip = server_->local_ip_;

        // Start tunnel if requested
        tunnel_ctrl_ = std::make_unique<Tunnel::TunnelController>();
        tunnel_ctrl_->set_log(on_log_);

        std::string share_url;
        if (cfg.tunnel != TunnelType::NONE) {
            if (tunnel_ctrl_->start(cfg.tunnel, port,
                                    cfg.ngrok_authtoken,
                                    cfg.tor_hidden_service_dir)) {
                share_url = tunnel_ctrl_->info.public_url;
                if (cfg.tunnel == TunnelType::TOR)
                    log("INFO", "Tor onion: " + tunnel_ctrl_->info.onion_address);
            } else {
                log("WARN", "Tunnel failed, using local address");
            }
        }

        if (share_url.empty())
            share_url = "qs://" + local_ip + ":" + std::to_string(port)
                        + "/" + cfg.session_id;

        // Print share info
        print_share_info(cfg, local_ip, port, share_url, files);

        // Generate QR
        auto qr = QRCode::generate(share_url);
        log("INFO", "\n=== QR CODE ===");
        std::cout << qr.ascii_art;
        log("INFO", "===============\n");

        // Save QR as SVG
        std::string svg_path = "qs_" + cfg.session_id + "_qr.svg";
        save_qr_svg(share_url, svg_path);

        current_cfg_ = cfg;
        return cfg;
    }

    // ── Receive files ────────────────────────────
    bool receive(const std::string& session_id,
                 const std::string& host,
                 int port,
                 const std::string& save_dir = ".",
                 const std::string& password = "") {
        Net::Client client;
        client.on_progress_ = on_progress_;
        client.on_complete_ = on_complete_;
        client.on_log_      = on_log_;
        return client.receive(host, port, save_dir, password, session_id);
    }

    // ── Receive via Tor ──────────────────────────
    bool receive_tor(const std::string& onion_host,
                     int onion_port,
                     const std::string& save_dir = ".",
                     const std::string& password = "") {
        log("INFO", "Connecting via Tor to " + onion_host);
        int s = Tunnel::TorManager::connect_via_tor(onion_host, onion_port);
        if (s < 0) { log("ERROR", "Tor connect failed"); return false; }

        // Use this socket directly (advanced: integrate with Net::Client)
        // For now, run standard receive through Tor proxy env
        setenv("SOCKS5_PROXY", "127.0.0.1:9050", 1);
        close(s); // Close test socket
        return receive("", onion_host, onion_port, save_dir, password);
    }

    // ── Stop server ──────────────────────────────
    void stop() {
        if (server_) { server_->stop(); server_.reset(); }
        if (tunnel_ctrl_) { tunnel_ctrl_->stop(); tunnel_ctrl_.reset(); }
    }

    SessionConfig current_config() const { return current_cfg_; }
    bool is_running() const { return server_ && server_->running_; }
    int  download_count() const { return server_ ? (int)server_->download_count_ : 0; }

private:
    std::unique_ptr<Net::Server>                  server_;
    std::unique_ptr<Tunnel::TunnelController>     tunnel_ctrl_;
    SessionConfig                                 current_cfg_;

    void log(const std::string& level, const std::string& msg) {
        if (on_log_) on_log_(level, msg);
        else std::cout << "[" << level << "] " << msg << "\n";
    }

    void print_share_info(const SessionConfig& cfg,
                          const std::string& ip, int port,
                          const std::string& url,
                          const std::vector<FileInfo>& files) {
        std::cout << "\n";
        std::cout << "╔══════════════════════════════════════════════════════╗\n";
        std::cout << "║           QUICKSHARE — File Ready to Send            ║\n";
        std::cout << "╠══════════════════════════════════════════════════════╣\n";
        std::cout << "║  Session ID : " << std::setw(38) << std::left << cfg.session_id << "║\n";
        std::cout << "║  Local IP   : " << std::setw(38) << std::left << (ip+":"+std::to_string(port)) << "║\n";
        std::cout << "║  Share URL  : " << std::setw(38) << std::left << url.substr(0,38) << "║\n";
        if (url.size() > 38)
            std::cout << "║             " << std::setw(40) << std::left << url.substr(38) << "║\n";
        if (cfg.password_required)
            std::cout << "║  Password   : PROTECTED                              ║\n";
        if (cfg.max_downloads > 0)
            std::cout << "║  Max DL     : " << std::setw(38) << std::left << cfg.max_downloads << "║\n";
        std::cout << "╠══════════════════════════════════════════════════════╣\n";
        for (auto& f : files) {
            std::string info = f.name + " (" + format_size(f.size) + ")";
            std::cout << "║  📄 " << std::setw(47) << std::left << info << "║\n";
            std::cout << "║     SHA256: " << f.hash_sha256.substr(0,40) << "  ║\n";
        }
        std::cout << "╚══════════════════════════════════════════════════════╝\n";

        // Receive command hint
        std::cout << "\nTo receive:\n";
        std::cout << "  quickshare receive " << cfg.session_id << " " << ip << " " << port << "\n\n";
    }

    std::string format_size(uint64_t bytes) {
        if (bytes >= 1024*1024*1024)
            return std::to_string(bytes/(1024*1024*1024)) + " GB";
        if (bytes >= 1024*1024)
            return std::to_string(bytes/(1024*1024)) + " MB";
        if (bytes >= 1024)
            return std::to_string(bytes/1024) + " KB";
        return std::to_string(bytes) + " B";
    }

    void save_qr_svg(const std::string& text, const std::string& path) {
        // Minimal SVG QR placeholder (libqrencode not available at compile time)
        std::ofstream f(path);
        if (!f) return;
        f << "<!-- QuickShare QR for: " << text << " -->\n";
        f << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"200\" height=\"220\">\n";
        f << "<rect width=\"200\" height=\"220\" fill=\"white\"/>\n";
        f << "<text x=\"10\" y=\"20\" font-size=\"10\">QuickShare QR</text>\n";
        f << "<text x=\"10\" y=\"40\" font-size=\"8\">" << text.substr(0,30) << "</text>\n";
        f << "<!-- Install libqrencode for real QR codes -->\n";
        f << "</svg>\n";
        log("INFO", "QR SVG saved: " + path);
    }
};

} // namespace QS

#endif // QS_SESSION_HPP

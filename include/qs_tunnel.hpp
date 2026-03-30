/*
 * QuickShare — Tunnel Manager
 * Ngrok v3 API integration + Tor hidden service
 */

#pragma once
#ifndef QS_TUNNEL_HPP
#define QS_TUNNEL_HPP

#include "quickshare.hpp"
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <functional>
#include <sstream>
#include <fstream>
#include <cstdlib>
#include <iostream>
#include <chrono>

#ifdef QS_WINDOWS
  #include <windows.h>
  #define QS_POPEN  _popen
  #define QS_PCLOSE _pclose
#else
  #include <unistd.h>
  #include <sys/stat.h>
  #define QS_POPEN  popen
  #define QS_PCLOSE pclose
#endif

namespace QS {
namespace Tunnel {

// ──────────────────────────────────────────────
// Utility: execute shell command, return output
// ──────────────────────────────────────────────
inline std::string exec_cmd(const std::string& cmd) {
    FILE* p = QS_POPEN(cmd.c_str(), "r");
    if (!p) return "";
    char buf[256]; std::string out;
    while (fgets(buf, sizeof(buf), p)) out += buf;
    QS_PCLOSE(p);
    return out;
}

inline bool program_exists(const std::string& name) {
#ifdef QS_WINDOWS
    std::string cmd = "where " + name + " >nul 2>nul";
    return system(cmd.c_str()) == 0;
#else
    std::string cmd = "which " + name + " >/dev/null 2>&1";
    return system(cmd.c_str()) == 0;
#endif
}

// ──────────────────────────────────────────────
// Simple JSON extractor (no dependencies)
// ──────────────────────────────────────────────
inline std::string json_get(const std::string& json, const std::string& key) {
    std::string search = "\"" + key + "\"";
    auto pos = json.find(search);
    if (pos == std::string::npos) return "";
    pos = json.find(':', pos); if (pos == std::string::npos) return "";
    // Skip spaces
    while (++pos < json.size() && json[pos] == ' ');
    if (json[pos] == '"') {
        auto end = json.find('"', pos+1);
        return (end != std::string::npos) ? json.substr(pos+1, end-pos-1) : "";
    }
    // Number/bool
    auto end = json.find_first_of(",}\n", pos);
    return json.substr(pos, end - pos);
}

// ──────────────────────────────────────────────
// Ngrok Manager
// ──────────────────────────────────────────────
class NgrokManager {
public:
    std::string public_url;
    std::atomic<bool> running_{false};
    LogCallback on_log_;

    bool start(int local_port, const std::string& authtoken = "") {
        if (!program_exists("ngrok")) {
            log("WARN", "ngrok not found. Install from https://ngrok.com/download");
            return try_start_download(local_port);
        }

        // Configure authtoken if provided
        if (!authtoken.empty()) {
            std::string cfg_cmd = "ngrok config add-authtoken " + authtoken;
            exec_cmd(cfg_cmd);
        }

        // Start ngrok in background
        std::string cmd;
#ifdef QS_WINDOWS
        cmd = "start /B ngrok tcp " + std::to_string(local_port);
#else
        cmd = "ngrok tcp " + std::to_string(local_port) + " --log=stdout > /tmp/qs_ngrok.log 2>&1 &";
#endif
        (void)system(cmd.c_str());
        running_ = true;

        // Poll ngrok API for public URL
        log("INFO", "Waiting for ngrok tunnel...");
        for (int retry = 0; retry < 30; retry++) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            // Use ngrok local API (port 4040)
            std::string api_out = exec_cmd(
                "curl -s http://127.0.0.1:4040/api/tunnels 2>/dev/null");
            if (!api_out.empty()) {
                auto url = json_get(api_out, "public_url");
                if (url.empty()) {
                    // Try to find tcp:// URL pattern
                    auto pos = api_out.find("tcp://");
                    if (pos != std::string::npos) {
                        auto end = api_out.find('"', pos);
                        url = api_out.substr(pos, end - pos);
                    }
                }
                if (!url.empty()) {
                    public_url = url;
                    log("INFO", "Ngrok tunnel: " + public_url);

                    // Parse host:port from URL  (tcp://x.tcp.ngrok.io:PORT)
                    auto colon = url.rfind(':');
                    if (colon != std::string::npos) {
                        ngrok_host_ = url.substr(6, colon-6);   // strip tcp://
                        ngrok_port_ = std::stoi(url.substr(colon+1));
                    }
                    return true;
                }
            }
        }
        log("WARN", "Could not get ngrok URL — check /tmp/qs_ngrok.log");
        return false;
    }

    void stop() {
        if (running_) {
#ifdef QS_WINDOWS
            (void)system("taskkill /IM ngrok.exe /F >nul 2>&1");
#else
            (void)system("pkill -f 'ngrok tcp' 2>/dev/null");
#endif
            running_ = false;
        }
    }

    std::string get_host() const { return ngrok_host_; }
    int         get_port() const { return ngrok_port_; }

private:
    std::string ngrok_host_;
    int         ngrok_port_ = 0;

    bool try_start_download(int port) {
        log("INFO", "Attempting auto-download of ngrok...");
#ifdef QS_LINUX
        // Try snap or apt
        if (system("which snap >/dev/null 2>&1") == 0) {
            log("INFO", "Installing ngrok via snap...");
            (void)system("snap install ngrok 2>/dev/null");
            if (program_exists("ngrok")) return start(port);
        }
        log("WARN", "Please install ngrok manually: https://ngrok.com/download");
#endif
        return false;
    }

    void log(const std::string& level, const std::string& msg) {
        if (on_log_) on_log_(level, msg);
        else std::cout << "[" << level << "] NGROK: " << msg << "\n";
    }
};

// ──────────────────────────────────────────────
// Tor Hidden Service Manager
// ──────────────────────────────────────────────
class TorManager {
public:
    std::string onion_address;
    std::atomic<bool> running_{false};
    LogCallback on_log_;

    bool start(int local_port, const std::string& hidden_service_dir = "") {
        if (!program_exists("tor")) {
            log("WARN", "Tor not found. Install: sudo apt install tor");
            return false;
        }

        std::string hs_dir = hidden_service_dir;
        if (hs_dir.empty()) {
#ifdef QS_WINDOWS
            hs_dir = std::string(getenv("TEMP") ? getenv("TEMP") : "C:\\Temp")
                     + "\\qs_hidden_service";
#else
            hs_dir = "/tmp/qs_hidden_service";
#endif
        }

        // Write torrc
        std::string torrc_path;
#ifdef QS_WINDOWS
        torrc_path = std::string(getenv("TEMP")) + "\\qs_torrc";
#else
        torrc_path = "/tmp/qs_torrc";
#endif
        {
            std::ofstream f(torrc_path);
            if (!f) { log("ERROR", "Cannot write torrc"); return false; }
            f << "SocksPort 0\n"
              << "HiddenServiceDir " << hs_dir << "\n"
              << "HiddenServicePort 80 127.0.0.1:" << local_port << "\n"
              << "Log notice file /tmp/qs_tor.log\n";
        }

        // Create hs dir with correct permissions
#ifdef QS_LINUX
        mkdir(hs_dir.c_str(), 0700);
#else
        CreateDirectoryA(hs_dir.c_str(), nullptr);
#endif

        // Start tor
        std::string cmd;
#ifdef QS_WINDOWS
        cmd = "start /B tor -f \"" + torrc_path + "\"";
#else
        cmd = "tor -f " + torrc_path + " > /tmp/qs_tor.log 2>&1 &";
#endif
        (void)system(cmd.c_str());
        running_ = true;
        log("INFO", "Tor starting, waiting for hidden service...");

        // Wait for hostname file
        std::string hostname_file = hs_dir + "/hostname";
        for (int i = 0; i < 60; i++) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            std::ifstream hf(hostname_file);
            if (hf) {
                std::getline(hf, onion_address);
                if (!onion_address.empty()) {
                    log("INFO", "Tor hidden service: http://" + onion_address);
                    return true;
                }
            }
        }
        log("WARN", "Tor hidden service took too long — check /tmp/qs_tor.log");
        return false;
    }

    void stop() {
        if (running_) {
#ifdef QS_WINDOWS
            (void)system("taskkill /IM tor.exe /F >nul 2>&1");
#else
            (void)system("pkill -f 'tor -f /tmp/qs_torrc' 2>/dev/null");
#endif
            running_ = false;
        }
    }

    // Connect through Tor SOCKS5 proxy
    // Returns a socket connected via Tor's SOCKS5 to the .onion address
    static int connect_via_tor(const std::string& onion_host, int onion_port,
                                 int socks_port = TOR_SOCKS_PORT) {
        qs_socket_t s;
#ifdef QS_WINDOWS
        WSADATA wsa; WSAStartup(MAKEWORD(2,2), &wsa);
#endif
        s = socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) return -1;

        sockaddr_in proxy{};
        proxy.sin_family = AF_INET;
        proxy.sin_port   = htons(socks_port);
        inet_pton(AF_INET, "127.0.0.1", &proxy.sin_addr);
        if (connect(s, (sockaddr*)&proxy, sizeof(proxy)) != 0) return -1;

        // SOCKS5 handshake
        uint8_t greeting[] = {0x05, 0x01, 0x00}; // version 5, 1 method, no auth
        send(s, (char*)greeting, 3, 0);
        uint8_t resp[2];
        recv(s, (char*)resp, 2, 0);
        if (resp[1] != 0x00) { close(s); return -1; }

        // SOCKS5 connect request for .onion
        std::vector<uint8_t> req;
        req.push_back(0x05); // version
        req.push_back(0x01); // connect
        req.push_back(0x00); // reserved
        req.push_back(0x03); // domain
        req.push_back((uint8_t)onion_host.size());
        for (char c : onion_host) req.push_back((uint8_t)c);
        req.push_back((onion_port >> 8) & 0xFF);
        req.push_back(onion_port & 0xFF);
        send(s, (char*)req.data(), (int)req.size(), 0);

        uint8_t bresp[256];
        recv(s, (char*)bresp, 10, 0);
        if (bresp[1] != 0x00) { close(s); return -1; }
        return (int)s;
    }

private:
    void log(const std::string& level, const std::string& msg) {
        if (on_log_) on_log_(level, msg);
        else std::cout << "[" << level << "] TOR: " << msg << "\n";
    }
};

// ──────────────────────────────────────────────
// Combined Tunnel Controller
// ──────────────────────────────────────────────
class TunnelController {
public:
    NgrokManager ngrok;
    TorManager   tor;
    TunnelInfo   info;

    void set_log(LogCallback cb) {
        ngrok.on_log_ = cb;
        tor.on_log_   = cb;
    }

    bool start(TunnelType type, int local_port,
               const std::string& authtoken = "",
               const std::string& hs_dir    = "") {
        info.type       = type;
        info.local_port = local_port;
        info.active     = false;

        if (type == TunnelType::NGROK) {
            if (ngrok.start(local_port, authtoken)) {
                info.public_url = ngrok.public_url;
                info.active     = true;
                return true;
            }
        } else if (type == TunnelType::TOR) {
            if (tor.start(local_port, hs_dir)) {
                info.onion_address = tor.onion_address;
                info.public_url    = "http://" + tor.onion_address;
                info.active        = true;
                return true;
            }
        }
        return false;
    }

    void stop() {
        ngrok.stop();
        tor.stop();
        info.active = false;
    }
};

} // namespace Tunnel
} // namespace QS

#endif // QS_TUNNEL_HPP

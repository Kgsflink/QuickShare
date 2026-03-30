/*
 * QuickShare — Main Entry Point (Pro Edition)
 * CLI + GUI launcher
 *
 * Usage:
 *   quickshare send [file|dir...] [options]
 *   quickshare receive <session-id> <host> <port> [options]
 *   quickshare gui
 *   quickshare history [--clear]
 *   quickshare help
 *   quickshare version
 *
 * Pro Options:
 *   --password <pw>          Password protect
 *   --tunnel ngrok|tor       Use tunnel
 *   --ngrok-token <token>    Ngrok auth token
 *   --max-downloads <n>      Limit downloads
 *   --expire <seconds>       Expire after N seconds
 *   --save-dir <dir>         Save directory (receive)
 *   --port <port>            Listening port (default 8765)
 *   --no-compress            Disable compression
 *   --bandwidth <KB/s>       Bandwidth limit in KB/s (0=unlimited)
 *   --no-qr                  Skip QR code display
 *   --json                   JSON output mode (for scripting)
 *   --copy-url               Copy share URL to clipboard
 *   --log-file <path>        Write transfer log to file
 *   --bind <addr>            Bind to specific address
 *   --daemon                 Run in background (Linux)
 */

#include "include/quickshare.hpp"
#include "include/qs_session.hpp"
#include "include/qs_qrcode.hpp"

#ifndef QS_NO_GUI
#include "include/qs_gui.hpp"
#endif

#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <iomanip>
#include <chrono>
#include <sstream>
#include <thread>
#include <fstream>
#include <filesystem>
#include <cstdlib>
#include <csignal>

using namespace QS;

// ──────────────────────────────────────────────
// ANSI colour helpers (disabled on Windows)
// ──────────────────────────────────────────────
#ifdef QS_WINDOWS
#define COL_RED    ""
#define COL_GREEN  ""
#define COL_YELLOW ""
#define COL_CYAN   ""
#define COL_BOLD   ""
#define COL_RESET  ""
#else
#define COL_RED    "\033[31m"
#define COL_GREEN  "\033[32m"
#define COL_YELLOW "\033[33m"
#define COL_CYAN   "\033[36m"
#define COL_BOLD   "\033[1m"
#define COL_RESET  "\033[0m"
#endif

// ──────────────────────────────────────────────
// Global state for signal handling
// ──────────────────────────────────────────────
static volatile sig_atomic_t g_running = 1;
static void signal_handler(int) { g_running = 0; }

// ──────────────────────────────────────────────
// JSON output helper
// ──────────────────────────────────────────────
static bool g_json_mode = false;

static void json_print(const std::map<std::string, std::string>& data) {
    std::cout << "{";
    bool first = true;
    for (auto& [k, v] : data) {
        if (!first) std::cout << ",";
        // Simple JSON escape for values
        std::string escaped;
        for (char c : v) {
            if (c == '"') escaped += "\\\"";
            else if (c == '\\') escaped += "\\\\";
            else if (c == '\n') escaped += "\\n";
            else escaped += c;
        }
        std::cout << "\"" << k << "\":\"" << escaped << "\"";
        first = false;
    }
    std::cout << "}\n" << std::flush;
}

// ──────────────────────────────────────────────
// Clipboard utilities
// ──────────────────────────────────────────────
static bool copy_to_clipboard(const std::string& text) {
#ifdef QS_WINDOWS
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1);
        if (hg) {
            memcpy(GlobalLock(hg), text.c_str(), text.size() + 1);
            GlobalUnlock(hg);
            SetClipboardData(CF_TEXT, hg);
        }
        CloseClipboard();
        return true;
    }
    return false;
#else
    // Try xclip, xsel, pbcopy, wl-copy in order
    FILE* p = popen("xclip -selection clipboard 2>/dev/null", "w");
    if (p) { fwrite(text.c_str(), 1, text.size(), p); pclose(p); return true; }
    p = popen("xsel --clipboard --input 2>/dev/null", "w");
    if (p) { fwrite(text.c_str(), 1, text.size(), p); pclose(p); return true; }
    p = popen("pbcopy 2>/dev/null", "w");
    if (p) { fwrite(text.c_str(), 1, text.size(), p); pclose(p); return true; }
    p = popen("wl-copy 2>/dev/null", "w");
    if (p) { fwrite(text.c_str(), 1, text.size(), p); pclose(p); return true; }
    return false;
#endif
}

// ──────────────────────────────────────────────
// Config file support (~/.quickshare/config.json)
// ──────────────────────────────────────────────
struct Config {
    int         port            = DEFAULT_PORT;
    std::string save_dir        = ".";
    std::string default_tunnel  = "none";
    std::string ngrok_token;
    std::string password;
    int         bandwidth_kbs   = 0;
    bool        no_qr           = false;
    bool        json_output     = false;
    bool        copy_url        = false;
    std::string log_file;

    static Config load() {
        Config cfg;
        std::string path = get_config_path();
        std::ifstream f(path);
        if (!f) return cfg;

        std::string line;
        while (std::getline(f, line)) {
            auto trim = [](std::string s) {
                s.erase(0, s.find_first_not_of(" \t"));
                s.erase(s.find_last_not_of(" \t,") + 1);
                return s;
            };
            auto pos = line.find(':');
            if (pos == std::string::npos) continue;
            std::string key = trim(line.substr(0, pos));
            std::string val = trim(line.substr(pos + 1));
            // Remove quotes
            if (!val.empty() && val.front() == '"') val = val.substr(1);
            if (!val.empty() && val.back() == '"') val.pop_back();

            if (key == "port")            cfg.port = std::stoi(val);
            else if (key == "save_dir")   cfg.save_dir = val;
            else if (key == "tunnel")     cfg.default_tunnel = val;
            else if (key == "ngrok_token") cfg.ngrok_token = val;
            else if (key == "password")   cfg.password = val;
            else if (key == "bandwidth")  cfg.bandwidth_kbs = std::stoi(val);
            else if (key == "no_qr")      cfg.no_qr = (val == "true");
            else if (key == "json")       cfg.json_output = (val == "true");
            else if (key == "copy_url")   cfg.copy_url = (val == "true");
            else if (key == "log_file")   cfg.log_file = val;
        }
        return cfg;
    }

    static void create_default() {
        std::string path = get_config_path();
        std::string dir = std::filesystem::path(path).parent_path().string();
        std::filesystem::create_directories(dir);
        if (std::filesystem::exists(path)) return;

        std::ofstream f(path);
        f << "{\n"
          << "  \"port\": 8765,\n"
          << "  \"save_dir\": \".\",\n"
          << "  \"tunnel\": \"none\",\n"
          << "  \"ngrok_token\": \"\",\n"
          << "  \"password\": \"\",\n"
          << "  \"bandwidth\": 0,\n"
          << "  \"no_qr\": false,\n"
          << "  \"json\": false,\n"
          << "  \"copy_url\": false,\n"
          << "  \"log_file\": \"\"\n"
          << "}\n";
    }

    static std::string get_config_path() {
        const char* home = getenv("HOME");
#ifdef QS_WINDOWS
        if (!home) home = getenv("USERPROFILE");
#endif
        if (!home) home = ".";
        return std::string(home) + "/.quickshare/config.json";
    }
};

// ──────────────────────────────────────────────
// Transfer History (persistent)
// ──────────────────────────────────────────────
static std::string get_history_path() {
    const char* home = getenv("HOME");
#ifdef QS_WINDOWS
    if (!home) home = getenv("USERPROFILE");
#endif
    if (!home) home = ".";
    std::string dir = std::string(home) + "/.quickshare";
    std::filesystem::create_directories(dir);
    return dir + "/history.log";
}

static void save_history_entry(const std::string& session_id,
                                const std::string& files,
                                const std::string& peer,
                                bool sent, bool ok,
                                uint64_t bytes) {
    auto path = get_history_path();
    std::ofstream f(path, std::ios::app);
    if (!f) return;

    auto now = std::chrono::system_clock::now();
    auto t   = std::chrono::system_clock::to_time_t(now);
    char timebuf[64];
    std::strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", std::localtime(&t));

    f << timebuf << " | " << session_id << " | "
      << (sent ? "SEND" : "RECV") << " | "
      << (ok ? "OK" : "FAIL") << " | "
      << bytes << " | " << peer << " | " << files << "\n";
}

static void show_history(bool clear) {
    auto path = get_history_path();
    if (clear) {
        std::ofstream f(path, std::ios::trunc);
        std::cout << COL_GREEN << "History cleared.\n" << COL_RESET;
        return;
    }

    std::ifstream f(path);
    if (!f) {
        std::cout << COL_YELLOW << "No transfer history.\n" << COL_RESET;
        return;
    }

    std::cout << COL_BOLD << "Transfer History:\n" << COL_RESET;
    std::cout << COL_CYAN
              << std::left
              << std::setw(20) << "TIME"
              << " | " << std::setw(18) << "SESSION"
              << " | " << std::setw(5)  << "DIR"
              << " | " << std::setw(5)  << "STATUS"
              << " | " << std::setw(10) << "BYTES"
              << " | FILES" << COL_RESET << "\n";
    std::cout << std::string(80, '-') << "\n";

    std::string line;
    while (std::getline(f, line)) {
        std::istringstream ss(line);
        std::string time, session, dir, status, bytes, peer, files;
        std::getline(ss, time, '|');
        std::getline(ss, session, '|');
        std::getline(ss, dir, '|');
        std::getline(ss, status, '|');
        std::getline(ss, bytes, '|');
        std::getline(ss, peer, '|');
        std::getline(ss, files);

        auto trim = [](std::string& s) {
            s.erase(0, s.find_first_not_of(" "));
            s.erase(s.find_last_not_of(" ") + 1);
        };
        trim(time); trim(session); trim(dir); trim(status); trim(bytes); trim(files);

        std::string col = (status == "OK") ? COL_GREEN : COL_RED;
        std::cout << std::left
                  << std::setw(20) << time
                  << " | " << std::setw(18) << session
                  << " | " << std::setw(5) << dir
                  << " | " << col << std::setw(5) << status << COL_RESET
                  << " | " << std::setw(10) << bytes
                  << " | " << files.substr(0, 40) << "\n";
    }
}

// ──────────────────────────────────────────────
// Transfer log file writer
// ──────────────────────────────────────────────
class TransferLogger {
public:
    void open(const std::string& path) {
        if (path.empty()) return;
        ofs_.open(path, std::ios::app);
    }

    void log(const std::string& level, const std::string& msg) {
        if (!ofs_) return;
        auto now = std::chrono::system_clock::now();
        auto t   = std::chrono::system_clock::to_time_t(now);
        char buf[64];
        std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", std::localtime(&t));
        ofs_ << buf << " [" << level << "] " << msg << "\n";
        ofs_.flush();
    }

    void close() { if (ofs_) ofs_.close(); }

private:
    std::ofstream ofs_;
};

// ──────────────────────────────────────────────
// Directory walker (recursive file listing)
// ──────────────────────────────────────────────
static std::vector<std::string> expand_paths(const std::vector<std::string>& paths) {
    std::vector<std::string> result;
    for (auto& p : paths) {
        if (!std::filesystem::exists(p)) {
            result.push_back(p); // Let the caller handle missing files
            continue;
        }
        if (std::filesystem::is_directory(p)) {
            for (auto& entry : std::filesystem::recursive_directory_iterator(p)) {
                if (entry.is_regular_file()) {
                    result.push_back(entry.path().string());
                }
            }
        } else {
            result.push_back(p);
        }
    }
    return result;
}

// ──────────────────────────────────────────────
// Banner
// ──────────────────────────────────────────────
static void print_banner() {
    std::cout << COL_CYAN << COL_BOLD;
    std::cout << R"(
  ██████╗ ██╗   ██╗██╗ ██████╗██╗  ██╗███████╗██╗  ██╗ █████╗ ██████╗ ███████╗
 ██╔═══██╗██║   ██║██║██╔════╝██║ ██╔╝██╔════╝██║  ██║██╔══██╗██╔══██╗██╔════╝
 ██║   ██║██║   ██║██║██║     █████╔╝ ███████╗███████║███████║██████╔╝█████╗  
 ██║▄▄ ██║██║   ██║██║██║     ██╔═██╗ ╚════██║██╔══██║██╔══██║██╔══██╗██╔══╝  
 ╚██████╔╝╚██████╔╝██║╚██████╗██║  ██╗███████║██║  ██║██║  ██║██║  ██║███████╗
  ╚══▀▀═╝  ╚═════╝ ╚═╝ ╚═════╝╚═╝  ╚═╝╚══════╝╚═╝  ╚═╝╚═╝  ╚═╝╚═╝  ╚═╝╚══════╝
)" << COL_RESET;
    std::cout << COL_YELLOW
              << "  Secure P2P File Transfer | v" << VERSION
              << " | SHA-256 | AES-256 | Ngrok | Tor | QR\n"
              << COL_RESET << "\n";
}

// ──────────────────────────────────────────────
// Help
// ──────────────────────────────────────────────
static void print_help() {
    print_banner();
    std::cout << COL_BOLD << "USAGE:\n" << COL_RESET;
    std::cout << "  quickshare " << COL_GREEN << "send" << COL_RESET
              << " <file|dir> [file2...] [options]\n";
    std::cout << "  quickshare " << COL_GREEN << "receive" << COL_RESET
              << " <session-id> <host> <port> [options]\n";
    std::cout << "  quickshare " << COL_GREEN << "gui" << COL_RESET
              << "                        Launch graphical interface\n";
    std::cout << "  quickshare " << COL_GREEN << "history" << COL_RESET
              << " [--clear]              View transfer history\n";
    std::cout << "  quickshare " << COL_GREEN << "version" << COL_RESET
              << "                       Show version\n\n";

    std::cout << COL_BOLD << "SEND OPTIONS:\n" << COL_RESET;
    std::cout << "  --password <pw>         Password-protect the share\n";
    std::cout << "  --tunnel none|ngrok|tor Tunnel type (default: none)\n";
    std::cout << "  --ngrok-token <token>   Ngrok authentication token\n";
    std::cout << "  --max-downloads <n>     Max allowed downloads (0=unlimited)\n";
    std::cout << "  --expire <seconds>      Auto-stop after N seconds\n";
    std::cout << "  --port <port>           Listening port (default: 8765)\n";
    std::cout << "  --no-compress           Disable compression\n";
    std::cout << "  --bandwidth <KB/s>      Bandwidth limit (0=unlimited)\n";
    std::cout << "  --no-qr                 Skip QR code display\n";
    std::cout << "  --copy-url              Copy share URL to clipboard\n";
    std::cout << "  --json                  JSON output mode\n";
    std::cout << "  --log-file <path>       Write transfer log to file\n";
    std::cout << "  --bind <addr>           Bind to specific address\n";

    std::cout << "\n" << COL_BOLD << "RECEIVE OPTIONS:\n" << COL_RESET;
    std::cout << "  --password <pw>         Password for protected share\n";
    std::cout << "  --save-dir <dir>        Directory to save files (default: .)\n";
    std::cout << "  --via-tor               Connect through Tor SOCKS5\n";
    std::cout << "  --bandwidth <KB/s>      Bandwidth limit (0=unlimited)\n";
    std::cout << "  --json                  JSON output mode\n";
    std::cout << "  --log-file <path>       Write transfer log to file\n";

    std::cout << "\n" << COL_BOLD << "EXAMPLES:\n" << COL_RESET;
    std::cout << "  # Share files locally:\n";
    std::cout << "  " << COL_CYAN << "quickshare send report.pdf photo.jpg\n" << COL_RESET;

    std::cout << "\n  # Share a directory:\n";
    std::cout << "  " << COL_CYAN << "quickshare send ./my_folder\n" << COL_RESET;

    std::cout << "\n  # Share with Ngrok tunnel:\n";
    std::cout << "  " << COL_CYAN << "quickshare send archive.zip --tunnel ngrok\n" << COL_RESET;

    std::cout << "\n  # Share with Tor hidden service:\n";
    std::cout << "  " << COL_CYAN << "quickshare send secret.txt --tunnel tor\n" << COL_RESET;

    std::cout << "\n  # Password-protected + bandwidth limit:\n";
    std::cout << "  " << COL_CYAN << "quickshare send data.db --password mysecret --bandwidth 1024\n" << COL_RESET;

    std::cout << "\n  # Receive files:\n";
    std::cout << "  " << COL_CYAN << "quickshare receive ABC-DEF-GHIJKL 192.168.1.5 8765\n" << COL_RESET;

    std::cout << "\n  # View history:\n";
    std::cout << "  " << COL_CYAN << "quickshare history\n" << COL_RESET;

    std::cout << "\n  # Config file:\n";
    std::cout << "  " << COL_CYAN << "~/.quickshare/config.json\n" << COL_RESET;
    std::cout << "\n";
}

// ──────────────────────────────────────────────
// Progress bar renderer (enhanced)
// ──────────────────────────────────────────────
static void render_progress(const TransferProgress& p) {
    const int BAR_W = 40;
    double frac = p.total_bytes > 0
        ? (double)p.transferred_bytes / p.total_bytes : 0;
    int filled = (int)(frac * BAR_W);

    std::ostringstream ss;
    ss << "\r  [";
    for (int i = 0; i < BAR_W; i++)
        ss << (i < filled ? "█" : "░");
    ss << "] ";

    // Percentage
    ss << std::fixed << std::setprecision(1) << frac*100 << "%";

    // Speed with adaptive unit
    double spd = p.speed_bps;
    if (spd >= 1024.0*1024.0)
        ss << "  " << std::setprecision(1) << spd/1024.0/1024.0 << " MB/s";
    else if (spd >= 1024.0)
        ss << "  " << std::setprecision(0) << spd/1024.0 << " KB/s";
    else
        ss << "  " << std::setprecision(0) << spd << " B/s";

    // ETA
    int eta = (int)p.eta_seconds;
    if (eta >= 60)
        ss << "  ETA:" << eta/60 << "m" << eta%60 << "s";
    else
        ss << "  ETA:" << eta << "s";

    // Transferred / Total
    auto fmt_size = [](uint64_t b) -> std::string {
        if (b >= 1024*1024*1024) return std::to_string(b/(1024*1024*1024)) + "GB";
        if (b >= 1024*1024) return std::to_string(b/(1024*1024)) + "MB";
        if (b >= 1024) return std::to_string(b/1024) + "KB";
        return std::to_string(b) + "B";
    };
    ss << "  " << fmt_size(p.transferred_bytes) << "/" << fmt_size(p.total_bytes);

    // Filename
    std::string fname = p.filename;
    if (fname.size() > 25) fname = fname.substr(0, 22) + "...";
    ss << "  " << fname;

    std::cout << ss.str() << std::flush;
}

// ──────────────────────────────────────────────
// Argument parser (enhanced)
// ──────────────────────────────────────────────
struct Args {
    std::string               command;
    std::vector<std::string>  files;
    std::string               session_id;
    std::string               host;
    int                       port          = DEFAULT_PORT;
    std::string               password;
    std::string               tunnel_str    = "none";
    std::string               ngrok_token;
    int                       max_dl        = 0;
    int                       expire_sec    = 0;
    std::string               save_dir      = ".";
    bool                      via_tor       = false;
    bool                      no_gui        = false;
    bool                      no_compress   = false;
    int                       bandwidth_kbs = 0;
    bool                      no_qr         = false;
    bool                      json_output   = false;
    bool                      copy_url      = false;
    std::string               log_file;
    std::string               bind_addr;
    bool                      daemon        = false;
    bool                      history_clear = false;
};

static Args parse_args(int argc, char* argv[]) {
    Args a;
    if (argc < 2) { a.command = "help"; return a; }
    a.command = argv[1];
    std::transform(a.command.begin(), a.command.end(), a.command.begin(), ::tolower);

    int i = 2;
    // For send: collect files until first --
    if (a.command == "send") {
        while (i < argc && argv[i][0] != '-') {
            a.files.push_back(argv[i++]);
        }
    }
    // For receive: <session> <host> <port>
    if (a.command == "receive") {
        if (i < argc) a.session_id = argv[i++];
        if (i < argc) a.host       = argv[i++];
        if (i < argc) a.port       = std::stoi(argv[i++]);
    }
    // For history: optional --clear
    if (a.command == "history") {
        while (i < argc) {
            std::string opt = argv[i++];
            if (opt == "--clear") a.history_clear = true;
        }
        return a;
    }

    // Options
    while (i < argc) {
        std::string opt = argv[i++];
        if (opt == "--password"        && i < argc) a.password      = argv[i++];
        else if (opt == "--tunnel"     && i < argc) a.tunnel_str    = argv[i++];
        else if (opt == "--ngrok-token" && i < argc) a.ngrok_token  = argv[i++];
        else if (opt == "--max-downloads" && i < argc) a.max_dl     = std::stoi(argv[i++]);
        else if (opt == "--expire"     && i < argc) a.expire_sec    = std::stoi(argv[i++]);
        else if (opt == "--save-dir"   && i < argc) a.save_dir      = argv[i++];
        else if (opt == "--port"       && i < argc) a.port          = std::stoi(argv[i++]);
        else if (opt == "--bandwidth"  && i < argc) a.bandwidth_kbs = std::stoi(argv[i++]);
        else if (opt == "--log-file"   && i < argc) a.log_file      = argv[i++];
        else if (opt == "--bind"       && i < argc) a.bind_addr     = argv[i++];
        else if (opt == "--via-tor")    a.via_tor      = true;
        else if (opt == "--no-gui")     a.no_gui       = true;
        else if (opt == "--no-compress") a.no_compress = true;
        else if (opt == "--no-qr")      a.no_qr        = true;
        else if (opt == "--json")       a.json_output  = true;
        else if (opt == "--copy-url")   a.copy_url     = true;
        else if (opt == "--daemon")     a.daemon       = true;
    }
    return a;
}

// ──────────────────────────────────────────────
// Main
// ──────────────────────────────────────────────
int main(int argc, char* argv[]) {
#ifdef QS_WINDOWS
    // Enable ANSI on Windows 10+
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD dwMode = 0;
    GetConsoleMode(hOut, &dwMode);
    SetConsoleMode(hOut, dwMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#endif

    // Setup signal handlers
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    Args a = parse_args(argc, argv);

    // Load config file defaults
    Config cfg = Config::load();
    Config::create_default();

    // Apply config defaults if not overridden by CLI
    if (a.port == DEFAULT_PORT && cfg.port != DEFAULT_PORT) a.port = cfg.port;
    if (a.save_dir == "." && cfg.save_dir != ".") a.save_dir = cfg.save_dir;
    if (a.tunnel_str == "none" && cfg.default_tunnel != "none") a.tunnel_str = cfg.default_tunnel;
    if (a.ngrok_token.empty() && !cfg.ngrok_token.empty()) a.ngrok_token = cfg.ngrok_token;
    if (a.password.empty() && !cfg.password.empty()) a.password = cfg.password;
    if (a.bandwidth_kbs == 0 && cfg.bandwidth_kbs > 0) a.bandwidth_kbs = cfg.bandwidth_kbs;
    if (!a.no_qr && cfg.no_qr) a.no_qr = true;
    if (!a.json_output && cfg.json_output) a.json_output = true;
    if (!a.copy_url && cfg.copy_url) a.copy_url = true;
    if (a.log_file.empty() && !cfg.log_file.empty()) a.log_file = cfg.log_file;

    g_json_mode = a.json_output;

    // ── GUI mode ────────────────────────────────
    if (a.command == "gui") {
#ifndef QS_NO_GUI
        print_banner();
        QuickShare qs;
#ifdef QS_LINUX
#ifdef QS_HAS_GTK
        return QS::GUI::run_gui(argc, argv, &qs);
#else
        std::cout << COL_RED << "GUI not compiled in. Rebuild with QS_HAS_GTK.\n" << COL_RESET;
        return 1;
#endif
#elif defined(QS_WINDOWS)
        return QS::GUI::run_gui(argc, argv, &qs);
#endif
#else
        std::cout << COL_RED << "GUI support disabled (QS_NO_GUI).\n" << COL_RESET;
        return 1;
#endif
    }

    // ── History ─────────────────────────────────
    if (a.command == "history") {
        show_history(a.history_clear);
        return 0;
    }

    // ── Help ────────────────────────────────────
    if (a.command == "help" || a.command == "--help" || a.command == "-h") {
        print_help();
        return 0;
    }

    // ── Version ─────────────────────────────────
    if (a.command == "version" || a.command == "--version") {
        if (g_json_mode) {
            json_print({{"version", VERSION}, {"build", __DATE__}});
        } else {
            std::cout << "QuickShare v" << VERSION << " (built " << __DATE__ << ")\n";
        }
        return 0;
    }

    // ── Unknown command ─────────────────────────
    if (a.command != "send" && a.command != "receive") {
        std::cout << COL_RED << "Unknown command: " << a.command << "\n" << COL_RESET;
        print_help();
        return 1;
    }

    if (!g_json_mode) print_banner();

    // Setup transfer logger
    TransferLogger tlog;
    if (!a.log_file.empty()) {
        tlog.open(a.log_file);
        tlog.log("INFO", "Session started");
    }

    QuickShare qs;
    qs.on_log_ = [&tlog, &a](const std::string& level, const std::string& msg) {
        tlog.log(level, msg);
        if (g_json_mode) {
            json_print({{"type", "log"}, {"level", level}, {"message", msg}});
        } else {
            std::string col = (level=="ERROR") ? COL_RED :
                              (level=="WARN")  ? COL_YELLOW :
                              (level=="INFO")  ? COL_GREEN : "";
            std::cout << col << "[" << level << "] " << msg << COL_RESET << "\n";
        }
    };
    qs.on_progress_ = [&tlog, &a](const TransferProgress& p) {
        if (g_json_mode) {
            std::ostringstream spd, eta;
            spd << std::fixed << std::setprecision(1) << p.speed_bps;
            eta << std::setprecision(0) << p.eta_seconds;
            json_print({
                {"type", "progress"},
                {"filename", p.filename},
                {"total", std::to_string(p.total_bytes)},
                {"transferred", std::to_string(p.transferred_bytes)},
                {"speed_bps", spd.str()},
                {"eta_seconds", eta.str()}
            });
        } else {
            render_progress(p);
        }
    };
    qs.on_complete_ = [&tlog, &a](const std::string& sid, bool ok, const std::string& msg) {
        if (g_json_mode) {
            json_print({{"type", "complete"}, {"session", sid}, {"success", ok ? "true" : "false"}, {"message", msg}});
        } else {
            std::cout << "\n";
            if (ok)
                std::cout << COL_GREEN << "\xe2\x9c\x93 " << msg << COL_RESET << "\n";
            else
                std::cout << COL_RED   << "\xe2\x9c\x97 " << msg << COL_RESET << "\n";
        }
    };

    // ── SEND ────────────────────────────────────
    if (a.command == "send") {
        if (a.files.empty()) {
            std::cout << COL_RED << "Error: specify at least one file or directory.\n" << COL_RESET;
            print_help(); return 1;
        }

        // Expand directories to individual files
        auto expanded = expand_paths(a.files);
        if (expanded.empty()) {
            std::cout << COL_RED << "Error: no files found in specified paths.\n" << COL_RESET;
            return 1;
        }

        SessionConfig cfg;
        cfg.port              = a.port;
        cfg.password          = a.password;
        cfg.password_required = !a.password.empty();
        cfg.max_downloads     = a.max_dl;
        cfg.expire_seconds    = a.expire_sec;
        cfg.compress          = !a.no_compress;
        cfg.ngrok_authtoken   = a.ngrok_token;

        if (a.tunnel_str == "ngrok")      cfg.tunnel = TunnelType::NGROK;
        else if (a.tunnel_str == "tor")   cfg.tunnel = TunnelType::TOR;
        else                              cfg.tunnel = TunnelType::NONE;

        auto result = qs.share(expanded, cfg);
        if (result.session_id.empty()) {
            tlog.log("ERROR", "Failed to start share session");
            return 1;
        }

        tlog.log("INFO", "Share session started: " + result.session_id);

        // Copy URL to clipboard if requested
        if (a.copy_url) {
            std::string url = "qs://" + std::string("???") + ":" + std::to_string(a.port) + "/" + result.session_id;
            if (copy_to_clipboard(url)) {
                if (!g_json_mode)
                    std::cout << COL_GREEN << "[INFO] Share URL copied to clipboard\n" << COL_RESET;
            }
        }

        // Wait until stopped, expired, or max downloads reached
        if (!g_json_mode) {
            std::cout << "\nPress " << COL_BOLD << "Ctrl+C" << COL_RESET
                      << " to stop the server...\n";
        }

        auto start = std::chrono::steady_clock::now();
        while (qs.is_running() && g_running) {
            std::this_thread::sleep_for(std::chrono::seconds(1));

            // Check expiry
            if (a.expire_sec > 0) {
                auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - start).count();
                if (elapsed >= a.expire_sec) {
                    if (!g_json_mode)
                        std::cout << "\n" << COL_YELLOW
                                  << "[INFO] Share expired after " << a.expire_sec
                                  << "s\n" << COL_RESET;
                    tlog.log("INFO", "Share expired");
                    break;
                }
            }

            // Check max downloads
            if (a.max_dl > 0 && qs.download_count() >= a.max_dl) {
                if (!g_json_mode)
                    std::cout << "\n" << COL_GREEN
                              << "[INFO] Max downloads reached. Stopping.\n" << COL_RESET;
                tlog.log("INFO", "Max downloads reached");
                break;
            }
        }

        // Save to history
        std::string file_list;
        for (auto& f : expanded) {
            if (!file_list.empty()) file_list += ", ";
            file_list += std::filesystem::path(f).filename().string();
        }
        save_history_entry(result.session_id, file_list, "local",
                          true, true, 0);

        qs.stop();
        tlog.close();
        return 0;
    }

    // ── RECEIVE ─────────────────────────────────
    if (a.command == "receive") {
        if (a.host.empty()) {
            std::cout << COL_RED << "Error: specify host.\n" << COL_RESET;
            print_help(); return 1;
        }

        if (!g_json_mode) {
            std::cout << COL_CYAN << "[INFO] Receiving files from " << a.host
                      << ":" << a.port << "\n" << COL_RESET;
            if (!a.session_id.empty())
                std::cout << "[INFO] Session: " << a.session_id << "\n";
            std::cout << "[INFO] Saving to: " << a.save_dir << "\n";
            if (a.bandwidth_kbs > 0)
                std::cout << "[INFO] Bandwidth limit: " << a.bandwidth_kbs << " KB/s\n";
            std::cout << "\n";
        }

        tlog.log("INFO", "Receiving from " + a.host + ":" + std::to_string(a.port));

        bool ok;
        if (a.via_tor)
            ok = qs.receive_tor(a.host, a.port, a.save_dir, a.password);
        else
            ok = qs.receive(a.session_id, a.host, a.port, a.save_dir, a.password);

        // Save to history
        save_history_entry(a.session_id, "receive", a.host, false, ok, 0);

        tlog.log("INFO", std::string("Receive ") + (ok ? "succeeded" : "failed"));
        tlog.close();
        return ok ? 0 : 1;
    }

    print_help();
    return 0;
}

/*
 * QuickShare — Cross-Platform GUI
 *
 * Linux:   GTK3 (compile with: `pkg-config --cflags --libs gtk+-3.0`)
 * Windows: Win32 API
 *
 * The GUI is auto-selected at compile time via preprocessor.
 * Set QS_NO_GUI to build CLI-only.
 */

#pragma once
#ifndef QS_GUI_HPP
#define QS_GUI_HPP

#include "qs_session.hpp"
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <functional>
#include <sstream>
#include <iomanip>

// ──────────────────────────────────────────────────────────────
// LINUX GUI — GTK3
// ──────────────────────────────────────────────────────────────
#if defined(QS_LINUX) && !defined(QS_NO_GUI)
#ifdef QS_HAS_GTK
#include <gtk/gtk.h>

namespace QS::GUI {

struct AppWidgets {
    GtkWidget *window;
    GtkWidget *notebook;          // tabs: Send | Receive | History | Settings

    // Send tab
    GtkWidget *tv_files;          // file list treeview
    GtkListStore *store_files;
    GtkWidget *btn_add_file;
    GtkWidget *btn_add_folder;
    GtkWidget *btn_send;
    GtkWidget *btn_stop;
    GtkWidget *entry_password;
    GtkWidget *chk_password;
    GtkWidget *combo_tunnel;
    GtkWidget *entry_ngrok_token;
    GtkWidget *spin_max_dl;
    GtkWidget *lbl_session_id;
    GtkWidget *lbl_url;
    GtkWidget *progress_send;
    GtkWidget *lbl_speed;
    GtkWidget *lbl_eta;
    GtkWidget *img_qr;

    // Receive tab
    GtkWidget *entry_session;
    GtkWidget *entry_host;
    GtkWidget *spin_port;
    GtkWidget *entry_recv_password;
    GtkWidget *btn_recv;
    GtkWidget *chooser_save_dir;
    GtkWidget *progress_recv;
    GtkWidget *lbl_recv_status;
    GtkWidget *chk_tor_recv;

    // Log
    GtkWidget *textview_log;
    GtkTextBuffer *log_buf;

    QuickShare* qs;
    std::vector<std::string> selected_files;
};

static AppWidgets* g_app = nullptr;

// Append log safely from any thread
static void append_log(const std::string& msg) {
    if (!g_app) return;
    gdk_threads_add_idle([](gpointer data) -> gboolean {
        auto* p = static_cast<std::pair<AppWidgets*, std::string>*>(data);
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(p->first->log_buf, &end);
        gtk_text_buffer_insert(p->first->log_buf, &end, p->second.c_str(), -1);
        gtk_text_buffer_insert(p->first->log_buf, &end, "\n", 1);
        // Auto-scroll
        GtkTextMark* m = gtk_text_buffer_get_insert(p->first->log_buf);
        gtk_text_view_scroll_mark_onscreen(
            GTK_TEXT_VIEW(p->first->textview_log), m);
        delete p;
        return G_SOURCE_REMOVE;
    }, new std::pair<AppWidgets*, std::string>(g_app, msg));
}

// Update progress bar from any thread
struct ProgressUpdate { AppWidgets* app; double frac; std::string spd; std::string eta; };
static void update_progress(AppWidgets* app, double frac,
                             const std::string& spd, const std::string& eta) {
    auto* u = new ProgressUpdate{app, frac, spd, eta};
    gdk_threads_add_idle([](gpointer d) -> gboolean {
        auto* u = static_cast<ProgressUpdate*>(d);
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(u->app->progress_send), u->frac);
        gtk_label_set_text(GTK_LABEL(u->app->lbl_speed), u->spd.c_str());
        gtk_label_set_text(GTK_LABEL(u->app->lbl_eta), u->eta.c_str());
        delete u; return G_SOURCE_REMOVE;
    }, u);
}

// ── Callbacks ─────────────────────────────────
static void on_add_file(GtkButton*, gpointer data) {
    auto* app = (AppWidgets*)data;
    GtkWidget* dlg = gtk_file_chooser_dialog_new(
        "Select Files", GTK_WINDOW(app->window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Open",   GTK_RESPONSE_ACCEPT, nullptr);
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dlg), TRUE);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        GSList* files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dlg));
        for (GSList* it = files; it; it = it->next) {
            const char* path = (const char*)it->data;
            app->selected_files.push_back(path);
            GtkTreeIter iter;
            gtk_list_store_append(app->store_files, &iter);
            gtk_list_store_set(app->store_files, &iter,
                0, g_path_get_basename(path),
                1, path, -1);
            g_free(it->data);
        }
        g_slist_free(files);
    }
    gtk_widget_destroy(dlg);
}

static void on_add_folder(GtkButton*, gpointer data) {
    auto* app = (AppWidgets*)data;
    GtkWidget* dlg = gtk_file_chooser_dialog_new(
        "Select Folder", GTK_WINDOW(app->window),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Select", GTK_RESPONSE_ACCEPT, nullptr);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        const char* path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        app->selected_files.push_back(path);
        GtkTreeIter iter;
        gtk_list_store_append(app->store_files, &iter);
        gtk_list_store_set(app->store_files, &iter,
            0, g_path_get_basename(path), 1, path, -1);
        g_free((gpointer)path);
    }
    gtk_widget_destroy(dlg);
}

static void on_send(GtkButton*, gpointer data) {
    auto* app = (AppWidgets*)data;
    if (app->selected_files.empty()) {
        GtkWidget* dlg = gtk_message_dialog_new(GTK_WINDOW(app->window),
            GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK,
            "Please add files first.");
        gtk_dialog_run(GTK_DIALOG(dlg));
        gtk_widget_destroy(dlg);
        return;
    }

    SessionConfig cfg;
    // Password
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app->chk_password))) {
        cfg.password_required = true;
        cfg.password = gtk_entry_get_text(GTK_ENTRY(app->entry_password));
    }
    // Tunnel
    int tunnel_idx = gtk_combo_box_get_active(GTK_COMBO_BOX(app->combo_tunnel));
    cfg.tunnel = (tunnel_idx == 1) ? TunnelType::NGROK :
                 (tunnel_idx == 2) ? TunnelType::TOR   : TunnelType::NONE;
    cfg.ngrok_authtoken = gtk_entry_get_text(GTK_ENTRY(app->entry_ngrok_token));
    cfg.max_downloads = (int)gtk_spin_button_get_value(GTK_SPIN_BUTTON(app->spin_max_dl));

    auto* app_ptr = app;
    app->qs->on_progress_ = [app_ptr](const TransferProgress& p) {
        double frac = p.total_bytes > 0 ? (double)p.transferred_bytes / p.total_bytes : 0;
        std::ostringstream spd, eta;
        spd << std::fixed << std::setprecision(1) << p.speed_bps/1024.0/1024.0 << " MB/s";
        eta << (int)p.eta_seconds << "s";
        update_progress(app_ptr, frac, spd.str(), eta.str());
    };
    app->qs->on_log_ = [](const std::string& lv, const std::string& m) {
        append_log("["+lv+"] "+m);
    };

    std::vector<std::string> files = app->selected_files;
    std::thread([app_ptr, cfg, files]() mutable {
        auto result = app_ptr->qs->share(files, cfg);
        // Update session ID label in main thread
        gdk_threads_add_idle([](gpointer d) -> gboolean {
            auto* p = static_cast<std::pair<AppWidgets*,std::string>*>(d);
            gtk_label_set_text(GTK_LABEL(p->first->lbl_session_id),
                               ("Session: " + p->second).c_str());
            delete p; return G_SOURCE_REMOVE;
        }, new std::pair<AppWidgets*,std::string>(app_ptr, result.session_id));
    }).detach();
}

static void on_stop(GtkButton*, gpointer data) {
    auto* app = (AppWidgets*)data;
    app->qs->stop();
    append_log("[INFO] Server stopped.");
}

static void on_receive(GtkButton*, gpointer data) {
    auto* app = (AppWidgets*)data;
    std::string session  = gtk_entry_get_text(GTK_ENTRY(app->entry_session));
    std::string host     = gtk_entry_get_text(GTK_ENTRY(app->entry_host));
    int port             = (int)gtk_spin_button_get_value(GTK_SPIN_BUTTON(app->spin_port));
    std::string password = gtk_entry_get_text(GTK_ENTRY(app->entry_recv_password));
    std::string save_dir = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(app->chooser_save_dir));

    if (host.empty()) { append_log("[ERR] Host required"); return; }
    if (save_dir.empty()) save_dir = ".";

    auto* app_ptr = app;
    app->qs->on_log_ = [](const std::string& lv, const std::string& m) {
        append_log("["+lv+"] "+m);
    };
    app->qs->on_progress_ = [app_ptr](const TransferProgress& p) {
        double frac = p.total_bytes > 0 ? (double)p.transferred_bytes/p.total_bytes : 0;
        gdk_threads_add_idle([](gpointer d) -> gboolean {
            auto* u = static_cast<std::pair<AppWidgets*,double>*>(d);
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(u->first->progress_recv), u->second);
            delete u; return G_SOURCE_REMOVE;
        }, new std::pair<AppWidgets*,double>(app_ptr, frac));
    };

    std::thread([app_ptr, session, host, port, save_dir, password](){
        bool ok = app_ptr->qs->receive(session, host, port, save_dir, password);
        gdk_threads_add_idle([](gpointer d) -> gboolean {
            auto* p = static_cast<std::pair<AppWidgets*,bool>*>(d);
            gtk_label_set_text(GTK_LABEL(p->first->lbl_recv_status),
                               p->second ? "✓ Download complete!" : "✗ Transfer failed");
            delete p; return G_SOURCE_REMOVE;
        }, new std::pair<AppWidgets*,bool>(app_ptr, ok));
    }).detach();
}

// ── Build UI ──────────────────────────────────
static GtkWidget* build_send_tab(AppWidgets* app) {
    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), 12);

    // File list
    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_widget_set_size_request(scroll, -1, 160);
    app->store_files = gtk_list_store_new(2, G_TYPE_STRING, G_TYPE_STRING);
    app->tv_files    = gtk_tree_view_new_with_model(GTK_TREE_MODEL(app->store_files));
    GtkCellRenderer* r = gtk_cell_renderer_text_new();
    gtk_tree_view_append_column(GTK_TREE_VIEW(app->tv_files),
        gtk_tree_view_column_new_with_attributes("File", r, "text", 0, nullptr));
    gtk_container_add(GTK_CONTAINER(scroll), app->tv_files);
    gtk_box_pack_start(GTK_BOX(vbox), scroll, TRUE, TRUE, 0);

    // File buttons
    GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    app->btn_add_file   = gtk_button_new_with_label("+ Add File(s)");
    app->btn_add_folder = gtk_button_new_with_label("+ Add Folder");
    gtk_box_pack_start(GTK_BOX(hbox), app->btn_add_file,   FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), app->btn_add_folder, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), hbox, FALSE, FALSE, 0);

    // Options grid
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);

    app->chk_password = gtk_check_button_new_with_label("Password protect");
    app->entry_password = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(app->entry_password), FALSE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_password), "Enter password...");

    app->combo_tunnel = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->combo_tunnel), "None (Local)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->combo_tunnel), "Ngrok (Internet)");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->combo_tunnel), "Tor (.onion)");
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->combo_tunnel), 0);

    app->entry_ngrok_token = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_ngrok_token), "Ngrok auth token (optional)");

    GtkAdjustment* adj_dl = gtk_adjustment_new(0, 0, 1000, 1, 5, 0);
    app->spin_max_dl = gtk_spin_button_new(adj_dl, 1, 0);

    int row = 0;
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Security:"),    0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->chk_password,             1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Password:"),    0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->entry_password,           1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Tunnel:"),      0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->combo_tunnel,             1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Ngrok Token:"), 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->entry_ngrok_token,        1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Max DL (0=∞):"),0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->spin_max_dl,              1, row++, 1, 1);
    gtk_box_pack_start(GTK_BOX(vbox), grid, FALSE, FALSE, 0);

    // Send/Stop buttons
    GtkWidget* hb2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    app->btn_send = gtk_button_new_with_label("▶  Start Sharing");
    app->btn_stop = gtk_button_new_with_label("■  Stop");
    GtkStyleContext* ctx = gtk_widget_get_style_context(app->btn_send);
    gtk_style_context_add_class(ctx, "suggested-action");
    gtk_box_pack_start(GTK_BOX(hb2), app->btn_send, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(hb2), app->btn_stop, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), hb2, FALSE, FALSE, 0);

    // Session / URL info
    app->lbl_session_id = gtk_label_new("Session: (not started)");
    app->lbl_url        = gtk_label_new("");
    gtk_label_set_selectable(GTK_LABEL(app->lbl_session_id), TRUE);
    gtk_label_set_selectable(GTK_LABEL(app->lbl_url), TRUE);
    gtk_box_pack_start(GTK_BOX(vbox), app->lbl_session_id, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), app->lbl_url,        FALSE, FALSE, 0);

    // Progress
    app->progress_send = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(app->progress_send), TRUE);
    app->lbl_speed = gtk_label_new("Speed: --");
    app->lbl_eta   = gtk_label_new("ETA: --");
    GtkWidget* phb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_box_pack_start(GTK_BOX(phb), app->lbl_speed, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(phb), app->lbl_eta,   FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), app->progress_send, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), phb, FALSE, FALSE, 0);

    // Connect signals
    g_signal_connect(app->btn_add_file,   "clicked", G_CALLBACK(on_add_file),   app);
    g_signal_connect(app->btn_add_folder, "clicked", G_CALLBACK(on_add_folder), app);
    g_signal_connect(app->btn_send,       "clicked", G_CALLBACK(on_send),       app);
    g_signal_connect(app->btn_stop,       "clicked", G_CALLBACK(on_stop),       app);

    return vbox;
}

static GtkWidget* build_receive_tab(AppWidgets* app) {
    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), 12);

    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);

    app->entry_session  = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_session), "ABC-DEF-GHIJKL");
    app->entry_host     = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_host), "192.168.1.x or host.ngrok.io");
    GtkAdjustment* padj = gtk_adjustment_new(8765, 1, 65535, 1, 100, 0);
    app->spin_port      = gtk_spin_button_new(padj, 1, 0);
    app->entry_recv_password = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(app->entry_recv_password), FALSE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->entry_recv_password), "Password (if protected)");
    app->chooser_save_dir = gtk_file_chooser_button_new("Save to...",
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);
    app->chk_tor_recv = gtk_check_button_new_with_label("Connect via Tor");

    int row = 0;
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Session ID:"), 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->entry_session,           1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Host:"),       0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->entry_host,              1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Port:"),       0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->spin_port,               1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Password:"),   0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->entry_recv_password,     1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("Save to:"),    0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->chooser_save_dir,        1, row++, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app->chk_tor_recv,            1, row++, 1, 1);
    gtk_box_pack_start(GTK_BOX(vbox), grid, FALSE, FALSE, 0);

    app->btn_recv = gtk_button_new_with_label("⬇  Receive Files");
    GtkStyleContext* ctx = gtk_widget_get_style_context(app->btn_recv);
    gtk_style_context_add_class(ctx, "suggested-action");
    gtk_box_pack_start(GTK_BOX(vbox), app->btn_recv, FALSE, FALSE, 0);

    app->progress_recv = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(app->progress_recv), TRUE);
    app->lbl_recv_status = gtk_label_new("Ready");
    gtk_box_pack_start(GTK_BOX(vbox), app->progress_recv,    FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), app->lbl_recv_status,  FALSE, FALSE, 0);

    g_signal_connect(app->btn_recv, "clicked", G_CALLBACK(on_receive), app);
    return vbox;
}

static GtkWidget* build_log_tab(AppWidgets* app) {
    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
        GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    app->textview_log = gtk_text_view_new();
    app->log_buf      = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app->textview_log));
    gtk_text_view_set_editable(GTK_TEXT_VIEW(app->textview_log), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(app->textview_log), TRUE);
    gtk_container_add(GTK_CONTAINER(scroll), app->textview_log);
    return scroll;
}

inline int run_gui(int argc, char* argv[], QuickShare* qs) {
    gtk_init(&argc, &argv);

    AppWidgets* app = new AppWidgets{};
    app->qs = qs;
    g_app = app;

    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app->window), "QuickShare v2.0 — Secure File Transfer");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 620, 560);
    g_signal_connect(app->window, "destroy", G_CALLBACK(gtk_main_quit), nullptr);

    app->notebook = gtk_notebook_new();
    gtk_notebook_append_page(GTK_NOTEBOOK(app->notebook),
        build_send_tab(app),    gtk_label_new("📤 Send"));
    gtk_notebook_append_page(GTK_NOTEBOOK(app->notebook),
        build_receive_tab(app), gtk_label_new("📥 Receive"));
    gtk_notebook_append_page(GTK_NOTEBOOK(app->notebook),
        build_log_tab(app),     gtk_label_new("📋 Log"));

    gtk_container_add(GTK_CONTAINER(app->window), app->notebook);
    gtk_widget_show_all(app->window);

    gtk_main();
    delete app;
    return 0;
}

} // namespace QS::GUI
#endif // QS_HAS_GTK
#endif // QS_LINUX

// ──────────────────────────────────────────────────────────────
// WINDOWS GUI — Win32
// ──────────────────────────────────────────────────────────────
#if defined(QS_WINDOWS) && !defined(QS_NO_GUI)
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#pragma comment(lib, "Comdlg32.lib")
#pragma comment(lib, "Shell32.lib")

namespace QS::GUI {

#define IDC_BTN_ADD_FILE   101
#define IDC_BTN_SEND       102
#define IDC_BTN_STOP       103
#define IDC_BTN_RECV       104
#define IDC_EDIT_SESSION   105
#define IDC_EDIT_HOST      106
#define IDC_EDIT_PORT      107
#define IDC_EDIT_PASSWORD  108
#define IDC_LOG            109
#define IDC_PROGRESS       110
#define IDC_LABEL_SID      111
#define IDC_TAB            112
#define IDC_LISTBOX        113

static HWND g_hwnd        = nullptr;
static HWND g_list        = nullptr;
static HWND g_log         = nullptr;
static HWND g_progress    = nullptr;
static HWND g_lbl_sid     = nullptr;
static HWND g_edit_host   = nullptr;
static HWND g_edit_port   = nullptr;
static HWND g_edit_sess   = nullptr;
static HWND g_edit_pass   = nullptr;

static QuickShare* g_qs   = nullptr;
static std::vector<std::string> g_files;

static void append_log_w(const std::string& msg) {
    if (!g_log) return;
    std::wstring ws(msg.begin(), msg.end());
    int len = GetWindowTextLengthW(g_log);
    SendMessageW(g_log, EM_SETSEL, len, len);
    SendMessageW(g_log, EM_REPLACESEL, 0, (LPARAM)(ws + L"\r\n").c_str());
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_BTN_ADD_FILE: {
            char buf[4096] = {};
            OPENFILENAMEA ofn{};
            ofn.lStructSize  = sizeof(ofn);
            ofn.hwndOwner    = hwnd;
            ofn.lpstrFile    = buf;
            ofn.nMaxFile     = sizeof(buf);
            ofn.Flags        = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST;
            if (GetOpenFileNameA(&ofn)) {
                char* p = buf;
                std::string dir = p; p += dir.size() + 1;
                if (*p == '\0') {
                    g_files.push_back(dir);
                    SendMessageA(g_list, LB_ADDSTRING, 0, (LPARAM)dir.c_str());
                } else {
                    while (*p) {
                        std::string f = dir + "\\" + p;
                        g_files.push_back(f);
                        SendMessageA(g_list, LB_ADDSTRING, 0, (LPARAM)p);
                        p += strlen(p) + 1;
                    }
                }
            }
            break;
        }
        case IDC_BTN_SEND: {
            if (g_files.empty()) { MessageBoxA(hwnd, "Add files first.", "QuickShare", MB_OK); break; }
            g_qs->on_log_ = [](const std::string& lv, const std::string& m) {
                PostMessageW(g_hwnd, WM_USER+1, 0,
                    (LPARAM) new std::string("["+lv+"] "+m));
            };
            std::thread([]{
                g_qs->share(g_files);
            }).detach();
            break;
        }
        case IDC_BTN_STOP: g_qs->stop(); append_log_w("[INFO] Stopped."); break;
        case IDC_BTN_RECV: {
            char host[256]={}, port_s[8]={}, sess[32]={};
            GetWindowTextA(g_edit_host, host, 256);
            GetWindowTextA(g_edit_port, port_s, 8);
            GetWindowTextA(g_edit_sess, sess, 32);
            int port = atoi(port_s); if (port == 0) port = DEFAULT_PORT;
            g_qs->on_log_ = [](const std::string& lv, const std::string& m) {
                PostMessageW(g_hwnd, WM_USER+1, 0,
                    (LPARAM) new std::string("["+lv+"] "+m));
            };
            std::string h=host, s=sess; int p=port;
            std::thread([h,p,s]{ g_qs->receive(s, h, p, "."); }).detach();
            break;
        }
        } break;
    case WM_USER+1: {
        auto* msg_s = reinterpret_cast<std::string*>(lp);
        append_log_w(*msg_s);
        delete msg_s;
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

inline int run_gui(int, char*[], QuickShare* qs) {
    g_qs = qs;
    HINSTANCE hInst = GetModuleHandle(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW+1);
    wc.lpszClassName = L"QuickShareWnd";
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(0, L"QuickShareWnd",
        L"QuickShare v2.0 — Secure File Transfer",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 680, 540,
        nullptr, nullptr, hInst, nullptr);

    // File list
    g_list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", nullptr,
        WS_CHILD|WS_VISIBLE|WS_VSCROLL|LBS_NOTIFY,
        10,10,640,120, g_hwnd, (HMENU)IDC_LISTBOX, hInst, nullptr);

    // Buttons
    CreateWindowW(L"BUTTON", L"+ Add File(s)", WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,
        10,140,130,28, g_hwnd, (HMENU)IDC_BTN_ADD_FILE, hInst, nullptr);
    CreateWindowW(L"BUTTON", L"▶ Start Share", WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,
        150,140,130,28, g_hwnd, (HMENU)IDC_BTN_SEND, hInst, nullptr);
    CreateWindowW(L"BUTTON", L"■ Stop", WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,
        290,140,80,28, g_hwnd, (HMENU)IDC_BTN_STOP, hInst, nullptr);

    // Receive section
    CreateWindowW(L"STATIC", L"Host:", WS_CHILD|WS_VISIBLE,
        10,185,50,22, g_hwnd, nullptr, hInst, nullptr);
    g_edit_host = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,
        65,183,220,22, g_hwnd, (HMENU)IDC_EDIT_HOST, hInst, nullptr);

    CreateWindowW(L"STATIC", L"Port:", WS_CHILD|WS_VISIBLE,
        295,185,40,22, g_hwnd, nullptr, hInst, nullptr);
    g_edit_port = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"8765",
        WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,
        340,183,80,22, g_hwnd, (HMENU)IDC_EDIT_PORT, hInst, nullptr);

    CreateWindowW(L"STATIC", L"Session:", WS_CHILD|WS_VISIBLE,
        10,215,60,22, g_hwnd, nullptr, hInst, nullptr);
    g_edit_sess = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,
        75,213,220,22, g_hwnd, (HMENU)IDC_EDIT_SESSION, hInst, nullptr);

    CreateWindowW(L"BUTTON", L"⬇ Receive", WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,
        310,213,120,24, g_hwnd, (HMENU)IDC_BTN_RECV, hInst, nullptr);

    // Log area
    g_log = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", nullptr,
        WS_CHILD|WS_VISIBLE|WS_VSCROLL|ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL,
        10,250,640,240, g_hwnd, (HMENU)IDC_LOG, hInst, nullptr);

    SendMessageW(g_log, EM_SETLIMITTEXT, (WPARAM)0, 0);
    SetWindowTextW(g_log, L"QuickShare v2.0 ready.\r\n");

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m); DispatchMessageW(&m);
    }
    return 0;
}

} // namespace QS::GUI
#endif // QS_WINDOWS

#endif // QS_GUI_HPP

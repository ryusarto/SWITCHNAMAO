#include "gofile.h"
#include "zip_extract.h"
#include "rar_extract.hpp"
#include "gfx.h"
#include "home_installer.hpp"
#include "installed_db.hpp"
#include "self_update.hpp"
#include "logo_bin.h"

#include <switch.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

#define APP_CUR_VERSION    "2.5.0"
#define GITHUB_OWNER_REPO  "ryusarto/SWITCHNAMAO"
#define INSTALLED_DB_PATH  "sdmc:/switch/SwitchNaMaoPorts/installed.json"
#define DEFAULT_NRO_PATH   "sdmc:/switch/SwitchNaMaoPorts/SwitchNaMaoPorts.nro"

#define MAX_NAV_DEPTH     16
#define LIST_VISIBLE_ROWS 7

// Gofile Dark Navy Palette
#define COL_BG          gfx_rgb(15, 23, 42)
#define COL_SIDEBAR     gfx_rgb(20, 29, 49)
#define COL_CARD        gfx_rgb(27, 38, 60)
#define COL_CARD_HOVER  gfx_rgb(36, 51, 80)
#define COL_BORDER      gfx_rgb(47, 63, 94)
#define COL_BORDER_SEL  gfx_rgb(59, 130, 246)
#define COL_BTN         gfx_rgb(38, 52, 78)
#define COL_BTN_SEL     gfx_rgb(37, 99, 235)
#define COL_TEXT        gfx_rgb(241, 245, 249)
#define COL_MUTED       gfx_rgb(148, 163, 184)
#define COL_AMBER       gfx_rgb(245, 197, 24)
#define COL_RED         gfx_rgb(239, 68, 68)
#define COL_GREEN       gfx_rgb(34, 197, 94)
#define COL_OVERLAY     gfx_rgba(7, 11, 22, 200)

enum SortMode {
    SORT_RECENT = 0,
    SORT_NAME_ASC = 1,
    SORT_SIZE_DESC = 2,
    SORT_SIZE_ASC = 3
};

struct NavFrame {
    char id[GOFILE_MAX_ID];
    char name[GOFILE_MAX_NAME];
    size_t cursor;
    size_t scroll;
};

static PadState g_pad;
static NavFrame g_nav_stack[MAX_NAV_DEPTH];
static int g_nav_depth = 0;
static GofileListing g_listing = {};
static ExtractMode g_extract_mode = EXTRACT_MODE_AUTO;
static SortMode g_sort_mode = SORT_RECENT;
static bool g_protect_configs = true;
static char g_status_msg[256] = "Pronto";
static bool g_is_applet_mode = false;
static GfxImage g_logo = {};
static InstalledDb g_installed_db;
static SelfUpdateInfo g_self_update;
static std::string g_self_nro_path = DEFAULT_NRO_PATH;

// Keeps the Switch screen awake and prevents sleep mode during downloads/extractions/installs
struct AlwaysAwakeGuard {
    AlwaysAwakeGuard() {
        appletSetMediaPlaybackState(true);
        appletSetAutoSleepDisabled(true);
    }
    ~AlwaysAwakeGuard() {
        appletSetAutoSleepDisabled(false);
        appletSetMediaPlaybackState(false);
    }
};

static void format_bytes(uint64_t bytes, char *out, size_t out_len) {
    if (bytes >= (1ULL << 30)) {
        snprintf(out, out_len, "%.2f GB", (double)bytes / (double)(1ULL << 30));
    } else if (bytes >= (1ULL << 20)) {
        snprintf(out, out_len, "%.1f MB", (double)bytes / (double)(1ULL << 20));
    } else if (bytes >= (1ULL << 10)) {
        snprintf(out, out_len, "%.1f KB", (double)bytes / (double)(1ULL << 10));
    } else {
        snprintf(out, out_len, "%llu B", (unsigned long long)bytes);
    }
}

static void format_date_br(int64_t ts, char *out, size_t out_len) {
    if (ts <= 0) {
        out[0] = '\0';
        return;
    }
    static const char *months[12] = {
        "jan.", "fev.", "mar.", "abr.", "mai.", "jun.",
        "jul.", "ago.", "set.", "out.", "nov.", "dez."
    };
    time_t t = (time_t)ts;
    struct tm *tmv = localtime(&t);
    if (!tmv) {
        out[0] = '\0';
        return;
    }
    snprintf(out, out_len, "%d de %s de %d, %02d:%02d",
             tmv->tm_mday, months[tmv->tm_mon % 12], tmv->tm_year + 1900,
             tmv->tm_hour, tmv->tm_min);
}

static uint64_t get_sd_free_bytes(void) {
    struct statvfs st;
    if (statvfs("sdmc:/", &st) != 0) return 0;
    return (uint64_t)st.f_bavail * (uint64_t)st.f_frsize;
}

static const char *sort_mode_label(SortMode m) {
    switch (m) {
        case SORT_RECENT:    return "Recentes";
        case SORT_NAME_ASC:  return "Nome (A-Z)";
        case SORT_SIZE_DESC: return "Maior";
        case SORT_SIZE_ASC:  return "Menor";
        default:             return "Recentes";
    }
}

static void sort_current_listing(void) {
    if (!g_listing.items || g_listing.count <= 1) return;
    std::sort(g_listing.items, g_listing.items + g_listing.count, [](const GofileItem& a, const GofileItem& b) {
        if (a.is_folder != b.is_folder) return a.is_folder;
        switch (g_sort_mode) {
            case SORT_RECENT:
                if (a.create_time != b.create_time) return a.create_time > b.create_time;
                return strcasecmp(a.name, b.name) < 0;
            case SORT_SIZE_DESC:
                if (a.size != b.size) return a.size > b.size;
                return strcasecmp(a.name, b.name) < 0;
            case SORT_SIZE_ASC:
                if (a.size != b.size) return a.size < b.size;
                return strcasecmp(a.name, b.name) < 0;
            case SORT_NAME_ASC:
            default:
                return strcasecmp(a.name, b.name) < 0;
        }
    });
}

static void draw_chrome(void) {
    gfx_clear(COL_BG);

    // Left Sidebar
    gfx_rect(0, 0, 76, GFX_H, COL_SIDEBAR);
    gfx_vline(76, 0, GFX_H, COL_BORDER);

    if (g_logo.pixels) {
        gfx_draw_image_scaled_circle(&g_logo, 14, 16, 48);
    } else {
        gfx_circle(38, 40, 22, COL_BTN_SEL);
    }

    gfx_rounded_rect(18, 92, 40, 40, 20, COL_CARD);
    gfx_icon_folder(28, 102, 20, COL_AMBER);
    gfx_icon_download(28, 160, 20, COL_MUTED);
    gfx_icon_refresh(28, 212, 20, COL_MUTED);

    // Top Header Bar
    gfx_text(104, 18, 24.0f, COL_TEXT, "Switch Na Mão Ports  v" APP_CUR_VERSION);

    char sd_str[48], free_s[24];
    format_bytes(get_sd_free_bytes(), free_s, sizeof(free_s));
    snprintf(sd_str, sizeof(sd_str), "SD livre: %s", free_s);
    int sdw = gfx_text_width(sd_str, 17.0f);
    int right_edge = GFX_W - sdw - 52;
    gfx_rounded_rect(right_edge, 16, sdw + 28, 30, 15, COL_CARD);
    gfx_rounded_rect_outline(right_edge, 16, sdw + 28, 30, 15, 1, COL_BORDER);
    gfx_text(right_edge + 14, 22, 17.0f, COL_MUTED, sd_str);

    if (g_self_update.available) {
        char upd[64];
        snprintf(upd, sizeof(upd), "Update %s [ZR]", g_self_update.latest_version.c_str());
        int uw = gfx_text_width(upd, 15.0f);
        right_edge -= (uw + 36);
        gfx_rounded_rect(right_edge, 17, uw + 24, 28, 14, gfx_rgb(20, 83, 45));
        gfx_rounded_rect_outline(right_edge, 17, uw + 24, 28, 14, 1, COL_GREEN);
        gfx_text(right_edge + 12, 23, 15.0f, gfx_rgb(187, 247, 208), upd);
    }

    if (g_is_applet_mode) {
        const char *warn = "Applet Mode (segure R)";
        int ww = gfx_text_width(warn, 15.0f);
        right_edge -= (ww + 36);
        gfx_rounded_rect(right_edge, 18, ww + 24, 26, 13, gfx_rgb(127, 29, 29));
        gfx_text(right_edge + 12, 23, 15.0f, gfx_rgb(254, 202, 202), warn);
    }

    // Hero Folder Card
    int cx = 104, cy = 62, cw = GFX_W - 132, ch = 84;
    gfx_rounded_rect(cx, cy, cw, ch, 12, COL_CARD);
    gfx_rounded_rect_outline(cx, cy, cw, ch, 12, 1, COL_BORDER);

    gfx_rounded_rect(cx + 18, cy + 16, 48, 48, 10, COL_BG);
    gfx_icon_folder(cx + 30, cy + 28, 24, COL_AMBER);

    const char *fname = g_listing.folder_name[0] ? g_listing.folder_name : "Port";
    gfx_text_clipped(cx + 80, cy + 14, 520, 22.0f, COL_TEXT, fname);

    char sub[160];
    snprintf(sub, sizeof(sub), "gofile.io/d/%s   •   %zu itens   •   %zu instalado(s)",
             GOFILE_ROOT_CONTENT_ID, g_listing.count, g_installed_db.records().size());
    gfx_text_clipped(cx + 80, cy + 40, 620, 15.0f, COL_MUTED, sub);

    // Status pills inside hero card
    gfx_rounded_rect(cx + 80, cy + 60, 146, 18, 9, COL_BG);
    gfx_text(cx + 90, cy + 61, 13.0f, COL_GREEN, "ZIP / RAR / NSP / NRO");

    gfx_rounded_rect(cx + 234, cy + 60, 140, 18, 9, COL_BG);
    gfx_text(cx + 244, cy + 61, 13.0f, g_protect_configs ? COL_GREEN : COL_RED,
             g_protect_configs ? "Proteção .ini: ON" : "Proteção .ini: OFF");

    // Right side quick action pills: Sort [ZL] and Installed Manager [-]
    char sort_lbl[48];
    snprintf(sort_lbl, sizeof(sort_lbl), "[ZL] Ordem: %s", sort_mode_label(g_sort_mode));
    int sw = gfx_text_width(sort_lbl, 15.0f);
    int sx = cx + cw - sw - 36;
    gfx_rounded_rect(sx, cy + 26, sw + 22, 32, 8, COL_BTN);
    gfx_rounded_rect_outline(sx, cy + 26, sw + 22, 32, 8, 1, COL_BORDER);
    gfx_text(sx + 11, cy + 33, 15.0f, COL_TEXT, sort_lbl);

    const char *mgr_lbl = "[-] Gerenciar";
    int mw = gfx_text_width(mgr_lbl, 15.0f);
    int mx = sx - mw - 32;
    gfx_rounded_rect(mx, cy + 26, mw + 22, 32, 8, COL_BTN);
    gfx_rounded_rect_outline(mx, cy + 26, mw + 22, 32, 8, 1, COL_BORDER);
    gfx_text(mx + 11, cy + 33, 15.0f, COL_TEXT, mgr_lbl);

    // Toolbar strip
    int ty = 158, th = 40;
    gfx_rounded_rect(cx, ty, cw, th, 10, COL_CARD);
    gfx_rounded_rect_outline(cx, ty, cw, th, 10, 1, COL_BORDER);
    gfx_text_clipped(cx + 18, ty + 11, cw - 360, 16.0f, COL_MUTED, g_status_msg);

    const char *tb_right = "[X] Atualizar   [Y] Proteção .ini   [L/R] Página";
    int rw = gfx_text_width(tb_right, 15.0f);
    gfx_text(cx + cw - rw - 16, ty + 12, 15.0f, COL_MUTED, tb_right);
}

static void draw_listing(void) {
    gfx_begin_frame();
    draw_chrome();

    int lx = 104, ly = 210, lw = GFX_W - 132, lh = 468;
    gfx_rounded_rect(lx, ly, lw, lh, 12, COL_CARD);
    gfx_rounded_rect_outline(lx, ly, lw, lh, 12, 1, COL_BORDER);

    NavFrame *cur = &g_nav_stack[g_nav_depth];
    if (g_listing.count == 0) {
        gfx_text_centered(lx + lw / 2, ly + lh / 2 - 12, 20.0f, COL_MUTED,
                          "Nenhum arquivo encontrado nesta pasta. Aperte [X] para atualizar.");
    } else {
        if (cur->cursor >= g_listing.count) cur->cursor = g_listing.count - 1;
        if (cur->cursor < cur->scroll) cur->scroll = cur->cursor;
        if (cur->cursor >= cur->scroll + LIST_VISIBLE_ROWS) {
            cur->scroll = cur->cursor - LIST_VISIBLE_ROWS + 1;
        }

        size_t end = cur->scroll + LIST_VISIBLE_ROWS;
        if (end > g_listing.count) end = g_listing.count;

        int row_h = 64;
        for (size_t i = cur->scroll; i < end; i++) {
            int row_idx = (int)(i - cur->scroll);
            int ry = ly + 10 + row_idx * row_h;
            const GofileItem *it = &g_listing.items[i];
            bool sel = (i == cur->cursor);

            if (sel) {
                gfx_rounded_rect(lx + 8, ry, lw - 16, row_h - 4, 8, COL_CARD_HOVER);
                gfx_rounded_rect_outline(lx + 8, ry, lw - 16, row_h - 4, 8, 1, COL_BORDER_SEL);
            } else if (row_idx > 0) {
                gfx_hline(lx + 16, ry - 2, lw - 32, gfx_rgba(47, 63, 94, 120));
            }

            bool is_zip = has_extension_ci(it->name, ".zip");
            bool is_rar = has_extension_ci(it->name, ".rar");
            bool is_nsp = has_extension_ci(it->name, ".nsp");
            if (it->is_folder) {
                gfx_icon_folder(lx + 24, ry + 18, 24, COL_AMBER);
            } else if (is_zip || is_rar) {
                gfx_icon_file(lx + 24, ry + 16, 26, COL_AMBER, true);
            } else if (is_nsp) {
                gfx_icon_file(lx + 24, ry + 16, 26, COL_GREEN, false);
            } else {
                gfx_icon_file(lx + 24, ry + 16, 26, COL_MUTED, false);
            }

            InstallMatchState match = it->is_folder
                ? InstallMatchState::NOT_INSTALLED
                : g_installed_db.matchItem(it->id, it->name, it->size, it->create_time);

            int badge_space = (match != InstallMatchState::NOT_INSTALLED) ? 130 : 0;
            gfx_text_clipped(lx + 64, ry + 9, lw - 250 - badge_space, 19.0f, COL_TEXT, it->name);

            // Installed / Update Available badge (like OQB-updater)
            if (match == InstallMatchState::INSTALLED_UP_TO_DATE) {
                int bx = lx + lw - 278;
                gfx_rounded_rect(bx, ry + 17, 108, 24, 12, gfx_rgb(20, 83, 45));
                gfx_text_centered(bx + 54, ry + 21, 13.0f, gfx_rgb(134, 239, 172), "Instalado");
            } else if (match == InstallMatchState::UPDATE_AVAILABLE) {
                int bx = lx + lw - 288;
                gfx_rounded_rect(bx, ry + 17, 118, 24, 12, gfx_rgb(120, 53, 15));
                gfx_text_centered(bx + 59, ry + 21, 13.0f, gfx_rgb(253, 224, 71), "Nova versão!");
            }

            char meta[220];
            if (it->is_folder) {
                snprintf(meta, sizeof(meta), "Pasta");
            } else {
                char sz[32], dt[64];
                format_bytes(it->size, sz, sizeof(sz));
                format_date_br(it->create_time, dt, sizeof(dt));
                if (it->folder_label[0] && dt[0]) {
                    snprintf(meta, sizeof(meta), "[%s]   •   %s   •   %s%s",
                             it->folder_label, dt, sz, (it->size >= 4294967295ULL) ? "   •   >4GB FAT32" : "");
                } else if (it->folder_label[0]) {
                    snprintf(meta, sizeof(meta), "[%s]   •   %s%s",
                             it->folder_label, sz, (it->size >= 4294967295ULL) ? "   •   >4GB FAT32" : "");
                } else if (dt[0]) {
                    snprintf(meta, sizeof(meta), "%s   •   %s%s",
                             dt, sz, (it->size >= 4294967295ULL) ? "   •   >4GB FAT32" : "");
                } else {
                    snprintf(meta, sizeof(meta), "%s%s",
                             sz, (it->size >= 4294967295ULL) ? "   •   >4GB FAT32" : "");
                }
            }
            gfx_text_clipped(lx + 64, ry + 34, lw - 310, 15.0f,
                             (it->size >= 4294967295ULL) ? gfx_rgb(251, 191, 36) : COL_MUTED, meta);

            int bw = 126, bh = 32;
            int bx = lx + lw - bw - 22;
            int by = ry + 14;
            gfx_rounded_rect(bx, by, bw, bh, 8, sel ? COL_BTN_SEL : COL_BTN);
            gfx_rounded_rect_outline(bx, by, bw, bh, 8, 1, sel ? COL_BORDER_SEL : COL_BORDER);
            if (!it->is_folder) {
                const char* btn_txt = (match == InstallMatchState::UPDATE_AVAILABLE) ? "Atualizar"
                                    : (match == InstallMatchState::INSTALLED_UP_TO_DATE) ? "Reinstalar"
                                    : "Instalar";
                gfx_icon_download(bx + 12, by + 8, 16, COL_TEXT);
                gfx_text(bx + 34, by + 7, 15.0f, COL_TEXT, btn_txt);
            } else {
                gfx_text_centered(bx + bw / 2, by + 7, 16.0f, COL_TEXT, "Abrir");
            }
        }

        if (g_listing.count > LIST_VISIBLE_ROWS) {
            int track_h = lh - 24;
            int thumb_h = (int)((track_h * LIST_VISIBLE_ROWS) / g_listing.count);
            if (thumb_h < 28) thumb_h = 28;
            int thumb_y = ly + 12 + (int)(((track_h - thumb_h) * cur->scroll) / (g_listing.count - LIST_VISIBLE_ROWS));
            gfx_rounded_rect(lx + lw - 7, thumb_y, 4, thumb_h, 2, COL_BORDER_SEL);
        }
    }

    const char *footer = (g_nav_depth > 0)
        ? "[A] Instalar  [B] Voltar  [ZL] Ordenar  [-] Gerenciar  [X] Atualizar  [Y] Proteção .ini  [+] Sair"
        : "[A] Instalar  [ZL] Ordenar  [-] Gerenciar/Desinstalar  [X] Atualizar  [Y] Proteção .ini  [+] Sair";
    gfx_text(104, GFX_H - 30, 15.0f, COL_MUTED, footer);

    gfx_end_frame();
}

static void draw_modal(const char *title, const char *line1, const char *line2,
                       double progress_pct, uint32_t accent, const char *footer_hint) {
    gfx_begin_frame();
    draw_chrome();
    gfx_rect(0, 0, GFX_W, GFX_H, COL_OVERLAY);

    int mw = 700, mh = 255;
    int mx = (GFX_W - mw) / 2;
    int my = (GFX_H - mh) / 2;

    gfx_rounded_rect(mx, my, mw, mh, 14, COL_CARD);
    gfx_rounded_rect_outline(mx, my, mw, mh, 14, 2, accent);

    gfx_text_clipped(mx + 28, my + 24, mw - 56, 23.0f, COL_TEXT, title);
    if (line1 && *line1) {
        gfx_text_clipped(mx + 28, my + 68, mw - 56, 17.0f, COL_MUTED, line1);
    }
    if (line2 && *line2) {
        gfx_text_clipped(mx + 28, my + 98, mw - 56, 16.0f, COL_MUTED, line2);
    }

    if (progress_pct >= 0.0) {
        int bx = mx + 28, by = my + 144, bw = mw - 56, bh = 18;
        gfx_rounded_rect(bx, by, bw, bh, 9, COL_BG);
        int fill = (int)((bw * progress_pct) / 100.0);
        if (fill > bw) fill = bw;
        if (fill > 0) gfx_rounded_rect(bx, by, fill, bh, 9, accent);
    }

    if (footer_hint && *footer_hint) {
        gfx_text(mx + 28, my + mh - 42, 16.0f, COL_TEXT, footer_hint);
    }

    gfx_end_frame();
}

static void wait_modal(const char *title, const char *line1, const char *line2, bool is_error) {
    draw_modal(title, line1, line2, -1.0, is_error ? COL_RED : COL_GREEN,
               "Aperte [A] ou [B] para continuar");
    while (appletMainLoop()) {
        padUpdate(&g_pad);
        u64 kDown = padGetButtonsDown(&g_pad);
        if (kDown & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus)) break;
        svcSleepThread(16000000ULL);
    }
}

static bool confirm_modal(const char *title, const char *line1, const char *line2) {
    draw_modal(title, line1, line2, -1.0, COL_RED,
               "[A] Confirmar remoção completa     |     [B] Cancelar");
    while (appletMainLoop()) {
        padUpdate(&g_pad);
        u64 kDown = padGetButtonsDown(&g_pad);
        if (kDown & HidNpadButton_A) return true;
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) return false;
        svcSleepThread(16000000ULL);
    }
    return false;
}

static void scan_downloads_cache(size_t& out_count, uint64_t& out_bytes);
static size_t clear_downloads_cache();

static void open_installed_manager(void) {
    size_t cursor = 0;
    size_t scroll = 0;

    auto draw_mgr = [&]() {
        gfx_begin_frame();
        gfx_clear(COL_BG);
        gfx_rect(0, 0, 76, GFX_H, COL_SIDEBAR);
        gfx_vline(76, 0, GFX_H, COL_BORDER);
        if (g_logo.pixels) gfx_draw_image_scaled_circle(&g_logo, 14, 16, 48);

        gfx_text(104, 22, 24.0f, COL_TEXT, "Meus Ports Instalados — Gerenciador");
        gfx_text(104, 54, 15.0f, COL_MUTED, "Desinstale completamente (remove ícone da Home + arquivos do SD).");

        int lx = 104, ly = 96, lw = GFX_W - 132, lh = 564;
        gfx_rounded_rect(lx, ly, lw, lh, 12, COL_CARD);
        gfx_rounded_rect_outline(lx, ly, lw, lh, 12, 1, COL_BORDER);

        const auto& recs = g_installed_db.records();
        if (recs.empty()) {
            gfx_text_centered(lx + lw / 2, ly + lh / 2 - 12, 19.0f, COL_MUTED,
                              "Nenhum port registrado ainda. Baixe um port pela lista principal!");
        } else {
            if (cursor >= recs.size()) cursor = recs.size() - 1;
            if (cursor < scroll) scroll = cursor;
            const size_t vis = 8;
            if (cursor >= scroll + vis) scroll = cursor - vis + 1;
            size_t end = std::min(recs.size(), scroll + vis);

            for (size_t i = scroll; i < end; i++) {
                int r = (int)(i - scroll);
                int ry = ly + 12 + r * 66;
                bool sel = (i == cursor);
                const auto& rec = recs[i];

                if (sel) {
                    gfx_rounded_rect(lx + 10, ry, lw - 20, 60, 8, COL_CARD_HOVER);
                    gfx_rounded_rect_outline(lx + 10, ry, lw - 20, 60, 8, 1, COL_RED);
                } else if (r > 0) {
                    gfx_hline(lx + 18, ry - 2, lw - 36, gfx_rgba(47, 63, 94, 120));
                }

                gfx_text_clipped(lx + 28, ry + 10, lw - 240, 19.0f, COL_TEXT, rec.name.c_str());

                char sz[32], meta[160];
                format_bytes(rec.size, sz, sizeof(sz));
                snprintf(meta, sizeof(meta), "%s   •   %zu arquivo(s) no SD%s",
                         sz, rec.files.size(), rec.title_id ? "   •   Ícone na Home" : "");
                gfx_text_clipped(lx + 28, ry + 35, lw - 240, 14.0f, COL_MUTED, meta);

                int bx = lx + lw - 166, by = ry + 14;
                gfx_rounded_rect(bx, by, 140, 32, 8, sel ? COL_RED : COL_BTN);
                gfx_text_centered(bx + 70, by + 7, 15.0f, COL_TEXT, "Desinstalar");
            }
        }

        size_t cache_cnt = 0;
        uint64_t cache_bytes = 0;
        scan_downloads_cache(cache_cnt, cache_bytes);
        char cache_sz[32], footer_buf[200];
        format_bytes(cache_bytes, cache_sz, sizeof(cache_sz));
        snprintf(footer_buf, sizeof(footer_buf),
                 "[A] Desinstalar port   |   [Y] Limpar downloads/parciais (%zu arq, %s)   |   [B] Voltar",
                 cache_cnt, cache_sz);
        gfx_text(104, GFX_H - 34, 15.0f, COL_MUTED, footer_buf);
        gfx_end_frame();
    };

    draw_mgr();
    while (appletMainLoop()) {
        padUpdate(&g_pad);
        u64 kDown = padGetButtonsDown(&g_pad);
        if (kDown & (HidNpadButton_B | HidNpadButton_Minus | HidNpadButton_Plus)) break;

        if (kDown & HidNpadButton_Y) {
            size_t cnt = 0;
            uint64_t bytes = 0;
            scan_downloads_cache(cnt, bytes);
            if (cnt == 0) {
                wait_modal("Cache de downloads limpo", "Não há downloads parciais ou temporários no SD.", "", false);
            } else {
                char sz[32], info[160];
                format_bytes(bytes, sz, sizeof(sz));
                snprintf(info, sizeof(info), "%zu arquivo(s) temporário(s) / parcial(is) — %s", cnt, sz);
                if (confirm_modal("Limpar downloads parciais?", info,
                                  "Apaga .part, .rar e .zip travados para poder baixar do zero.")) {
                    size_t n = clear_downloads_cache();
                    snprintf(g_status_msg, sizeof(g_status_msg), "Cache limpo: %zu arquivo(s) removido(s).", n);
                    wait_modal("Downloads parciais apagados!", g_status_msg,
                               "Agora você pode baixar e instalar novamente do zero.", false);
                }
            }
            draw_mgr();
            continue;
        }

        const auto& recs = g_installed_db.records();
        if (!recs.empty()) {
            if (kDown & HidNpadButton_AnyUp) {
                cursor = (cursor == 0) ? (recs.size() - 1) : (cursor - 1);
                draw_mgr();
            } else if (kDown & HidNpadButton_AnyDown) {
                cursor = (cursor + 1) % recs.size();
                draw_mgr();
            } else if (kDown & HidNpadButton_A) {
                const auto rec = recs[cursor];
                if (confirm_modal("Desinstalar por completo?", rec.name.c_str(),
                                  "Remove o ícone da Home e todos os arquivos deste port no SD.")) {
                    draw_modal("Desinstalando...", rec.name.c_str(), "Removendo da Home e do cartão SD...", -1.0, COL_RED, "");
                    std::string rep;
                    g_installed_db.uninstallByIndex(cursor, INSTALLED_DB_PATH, rep);
                    snprintf(g_status_msg, sizeof(g_status_msg), "%s", rep.c_str());
                    wait_modal("Desinstalado!", rep.c_str(), "Espaço liberado no SD.", false);
                }
                draw_mgr();
            }
        }
        svcSleepThread(16000000ULL);
    }
}

static int choice_modal_axb(const char *title, const char *line1, const char *line2, const char *footer) {
    draw_modal(title, line1, line2, -1.0, COL_AMBER, footer);
    while (appletMainLoop()) {
        padUpdate(&g_pad);
        u64 kDown = padGetButtonsDown(&g_pad);
        if (kDown & HidNpadButton_A) return 1;
        if (kDown & HidNpadButton_X) return 2;
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) return 0;
        svcSleepThread(16000000ULL);
    }
    return 0;
}

static void remove_path_recursive(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path.c_str());
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != nullptr) {
                if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
                remove_path_recursive(path + "/" + ent->d_name);
            }
            closedir(d);
        }
        rmdir(path.c_str());
    } else {
        unlink(path.c_str());
    }
}

static void scan_downloads_cache(size_t& out_count, uint64_t& out_bytes) {
    out_count = 0;
    out_bytes = 0;
    DIR *d = opendir(GOFILE_DOWNLOAD_DIR);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        std::string full = std::string(GOFILE_DOWNLOAD_DIR) + "/" + ent->d_name;
        struct stat st;
        if (stat(full.c_str(), &st) == 0) {
            out_count++;
            if (!S_ISDIR(st.st_mode)) out_bytes += (uint64_t)st.st_size;
        }
    }
    closedir(d);
}

static size_t clear_downloads_cache() {
    size_t removed = 0;
    DIR *d = opendir(GOFILE_DOWNLOAD_DIR);
    if (!d) return 0;
    std::vector<std::string> names;
    struct dirent *ent;
    while ((ent = readdir(d)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        names.emplace_back(ent->d_name);
    }
    closedir(d);
    for (const auto& n : names) {
        remove_path_recursive(std::string(GOFILE_DOWNLOAD_DIR) + "/" + n);
        removed++;
    }
    return removed;
}

static void on_catalog_scan_progress(int cur_sub, int total_subs, const char *folder_name, void *userdata) {
    (void)userdata;
    double pct = (total_subs > 0) ? ((double)cur_sub * 100.0 / (double)total_subs) : 0.0;
    char l1[96];
    snprintf(l1, sizeof(l1), "Indexando subpasta %d de %d...", cur_sub, total_subs);
    draw_modal("Atualizando catálogo completo...", l1, folder_name ? folder_name : "", pct, COL_BORDER_SEL, "");
}

static bool load_current_folder(bool force_refresh) {
    draw_modal(force_refresh ? "Atualizando catálogo no Gofile..." : "Carregando catálogo de ports...",
               force_refresh ? "Varrendo pasta principal e todas as subpastas..." : "Lendo cache local / conectando ao Gofile...",
               "Todos os ports (inclusive de subpastas) ficam numa lista única.",
               -1.0, COL_BORDER_SEL, "");

    AlwaysAwakeGuard awake;
    char err[256] = {0};
    GofileListing next = {};
    if (!gofile_load_flat_catalog(GOFILE_ROOT_CONTENT_ID, force_refresh, &next,
                                  on_catalog_scan_progress, nullptr, err, sizeof(err))) {
        snprintf(g_status_msg, sizeof(g_status_msg), "Erro: %s", err);
        return false;
    }

    gofile_free_listing(&g_listing);
    g_listing = next;
    sort_current_listing();
    g_nav_stack[0].cursor = 0;
    g_nav_stack[0].scroll = 0;
    snprintf(g_status_msg, sizeof(g_status_msg), "%zu ports prontos (%s)",
             g_listing.count, force_refresh ? "atualizado do Gofile" : "carregado");
    return true;
}

struct DlUiState {
    const char *filename;
    u64 last_draw_tick;
};

static bool on_download_progress(uint64_t downloaded, uint64_t total, double speed_bps, void *userdata) {
    DlUiState *ui = (DlUiState *)userdata;

    padUpdate(&g_pad);
    u64 kDown = padGetButtonsDown(&g_pad);
    if (kDown & HidNpadButton_B) {
        return false;
    }

    u64 now = armGetSystemTick();
    if (armTicksToNs(now - ui->last_draw_tick) < 160000000ULL && downloaded < total) {
        return true;
    }
    ui->last_draw_tick = now;

    double pct = (total > 0) ? ((double)downloaded * 100.0 / (double)total) : 0.0;
    if (pct > 100.0) pct = 100.0;

    char dl_s[32], tot_s[32], sp_s[32], line2[160];
    format_bytes(downloaded, dl_s, sizeof(dl_s));
    format_bytes(total, tot_s, sizeof(tot_s));
    format_bytes((uint64_t)(speed_bps > 0 ? speed_bps : 0), sp_s, sizeof(sp_s));
    snprintf(line2, sizeof(line2), "%.1f%%   •   %s / %s   •   %s/s", pct, dl_s, tot_s, sp_s);

    draw_modal("Etapa 1/3 — Baixando do Gofile...", ui->filename, line2, pct,
               COL_BORDER_SEL, "Aperte [B] para cancelar (retoma de onde parou depois)");
    return true;
}

struct ExtractCbCtx {
    u64 last_tick = 0;
    std::vector<std::string> extracted_files;
};

static bool on_extract_progress(uint32_t current, uint32_t total, const char *filename, void *userdata) {
    auto* ctx = static_cast<ExtractCbCtx*>(userdata);

    padUpdate(&g_pad);
    u64 kDown = padGetButtonsDown(&g_pad);
    u64 kHeld = padGetButtons(&g_pad);
    if ((kDown & HidNpadButton_B) || (kHeld & HidNpadButton_B)) {
        return false; // Cancel extraction immediately
    }

    u64 now = armGetSystemTick();
    if (armTicksToNs(now - ctx->last_tick) < 140000000ULL && current < total) {
        return true;
    }
    ctx->last_tick = now;

    double pct = (total > 0) ? ((double)current * 100.0 / (double)total) : 0.0;
    char l1[64];
    if (total == 1000) {
        snprintf(l1, sizeof(l1), "Progresso: %.1f%%", pct);
    } else {
        snprintf(l1, sizeof(l1), "Arquivo %u de %u (%.0f%%)", current, total, pct);
    }
    draw_modal("Etapa 2/3 — Extraindo arquivos para o SD...", l1, filename ? filename : "", pct,
               COL_AMBER, "Tela sempre ligada (Always Awake)   |   [B] Cancelar");
    return true;
}

static void on_file_recorded(const char *full_path, void *userdata) {
    auto* ctx = static_cast<ExtractCbCtx*>(userdata);
    if (full_path && *full_path) {
        ctx->extracted_files.emplace_back(full_path);
    }
}

static void handle_download_item(const GofileItem *item) {
    if (item->size >= 4294967295ULL) {
        wait_modal("Arquivo maior que 4 GB (limite FAT32)",
                   "Cartões FAT32 não suportam salvar um único arquivo acima de 4 GB.",
                   "Para arquivos >4 GB, baixe pelo PC ou instale via USB/DBI.", true);
        return;
    }

    uint64_t free_bytes = get_sd_free_bytes();
    uint64_t needed = item->size + (item->size / 10);
    if (free_bytes > 0 && item->size > 0 && free_bytes < needed) {
        char msg1[128], need_s[32], free_s[32];
        format_bytes(needed, need_s, sizeof(need_s));
        format_bytes(free_bytes, free_s, sizeof(free_s));
        snprintf(msg1, sizeof(msg1), "Livre: %s | Necessário para download: %s", free_s, need_s);
        wait_modal("Espaço insuficiente no cartão SD", msg1,
                   "Use [-] Gerenciar para remover ports antigos e liberar espaço.", true);
        return;
    }

    char dl_path[512], part_path[528];
    snprintf(dl_path, sizeof(dl_path), "%s/%s", GOFILE_DOWNLOAD_DIR, item->name);
    snprintf(part_path, sizeof(part_path), "%s.part", dl_path);

    // Check existing downloaded or partial file and let the user choose resume vs clean restart
    bool already_downloaded = false;
    struct stat st_dl, st_part;
    bool has_dl = (stat(dl_path, &st_dl) == 0);
    bool has_part = (stat(part_path, &st_part) == 0 && st_part.st_size > 0);
    if (has_dl && item->size > 0 && (uint64_t)st_dl.st_size == item->size) {
        int ch = choice_modal_axb("Arquivo já está baixado no SD",
                                  item->name,
                                  "Se a extração travou antes, apague e baixe do zero com [X].",
                                  "[A] Extrair agora   |   [X] Apagar e baixar do zero   |   [B] Voltar");
        if (ch == 0) return;
        if (ch == 2) {
            remove_path_recursive(dl_path);
            remove_path_recursive(part_path);
            already_downloaded = false;
        } else {
            already_downloaded = true;
        }
    } else if (has_dl || has_part) {
        int ch = choice_modal_axb("Download anterior incompleto encontrado",
                                  item->name,
                                  "Você pode continuar de onde parou ou apagar e recomeçar limpo.",
                                  "[A] Continuar download   |   [X] Apagar e baixar do zero   |   [B] Voltar");
        if (ch == 0) return;
        if (ch == 2) {
            remove_path_recursive(dl_path);
            remove_path_recursive(part_path);
        } else if (has_dl) {
            // Corrupted/wrong-size final file: remove it so download runs cleanly
            remove_path_recursive(dl_path);
        }
    }

    // Keep Switch awake during the entire download + extraction + Home install pipeline!
    AlwaysAwakeGuard awake;

    char err[256] = {0};
    if (!already_downloaded) {
        DlUiState ui = { item->name, 0 };
        bool cancelled = false;

        if (!gofile_download_file(item, dl_path, on_download_progress, &ui, &cancelled, err, sizeof(err))) {
            if (cancelled) {
                snprintf(g_status_msg, sizeof(g_status_msg), "Download cancelado (progresso salvo em .part).");
            } else {
                wait_modal("Erro no download", err, "Tente novamente com [A] ou atualize o catálogo com [X].", true);
                snprintf(g_status_msg, sizeof(g_status_msg), "Erro: %s", err);
            }
            return;
        }
    }

    InstalledPortRecord rec;
    rec.gofile_id = item->id;
    rec.name = item->name;
    rec.size = item->size;
    rec.create_time = item->create_time;

    if (has_extension_ci(item->name, ".zip") || has_extension_ci(item->name, ".rar")) {
        bool is_rar = has_extension_ci(item->name, ".rar");
        ExtractCbCtx ectx;
        ZipExtractResult xres = {};
        bool ext_ok = is_rar
            ? extract_switch_rar(dl_path, item->name, g_extract_mode, g_protect_configs,
                                 on_extract_progress, on_file_recorded, &ectx, &xres, err, sizeof(err))
            : extract_switch_zip(dl_path, item->name, g_extract_mode, g_protect_configs,
                                 on_extract_progress, on_file_recorded, &ectx, &xres, err, sizeof(err));
        if (!ext_ok) {
            wait_modal(is_rar ? "Erro ao extrair RAR" : "Erro ao extrair ZIP", err,
                       "Arquivo mantido em /switch/SwitchNaMaoPorts/downloads/", true);
            snprintf(g_status_msg, sizeof(g_status_msg), "Erro %s: %s", is_rar ? "RAR" : "ZIP", err);
            return;
        }
        unlink(dl_path);
        rec.files = std::move(ectx.extracted_files);

        if (xres.extracted_nsp[0] != '\0') {
            std::string nsp_err;
            uint64_t tid = 0;
            bool nsp_ok = installNspToHome(
                xres.extracted_nsp,
                [](int step, int total, const std::string& lbl) {
                    double pct = (total > 0) ? (static_cast<double>(step) * 100.0 / total) : 0.0;
                    draw_modal("Etapa 3/3 — Instalando NSP na Home...", lbl.c_str(),
                               "Registrando jogo/forwarder no menu HOME do Switch...", pct, COL_GREEN, "");
                },
                tid, nsp_err);

            if (nsp_ok) {
                unlink(xres.extracted_nsp);
                rec.title_id = tid;
                g_installed_db.upsert(rec);
                g_installed_db.save(INSTALLED_DB_PATH);
                char info[512];
                snprintf(info, sizeof(info), "Extraído em %s + NSP na Home! (%u cfg preservados)",
                         xres.target_dir, xres.skipped_configs);
                wait_modal("Port pronto para jogar na Home!", info,
                           "Volte para o menu HOME do Switch — o jogo já está lá!", false);
                snprintf(g_status_msg, sizeof(g_status_msg), "Pronto na Home: %s", item->name);
            } else {
                wait_modal("Arquivos extraídos, mas falha ao instalar NSP",
                           nsp_err.c_str(), xres.extracted_nsp, true);
                snprintf(g_status_msg, sizeof(g_status_msg), "Erro NSP: %s", nsp_err.c_str());
            }
        } else if (xres.extracted_nro[0] != '\0') {
            std::string fwd_name, fwd_err;
            uint64_t tid = 0;
            bool fwd_ok = installNroForwarderToHome(
                xres.extracted_nro,
                [](int step, int total, const std::string& lbl) {
                    double pct = (total > 0) ? (static_cast<double>(step) * 100.0 / total) : 0.0;
                    draw_modal("Etapa 3/3 — Criando ícone na Home...", lbl.c_str(),
                               "Instalando forwarder no menu HOME do Switch...", pct, COL_GREEN, "");
                },
                fwd_name, tid, fwd_err);

            rec.title_id = fwd_ok ? tid : 0;
            g_installed_db.upsert(rec);
            g_installed_db.save(INSTALLED_DB_PATH);

            if (fwd_ok) {
                char info[512];
                snprintf(info, sizeof(info), "Port '%s' pronto na Home! (%u cfg preservados)",
                         fwd_name.c_str(), xres.skipped_configs);
                wait_modal("Port pronto para jogar na Home!", info,
                           "Volte para o menu HOME do Switch — o ícone já está lá!", false);
                snprintf(g_status_msg, sizeof(g_status_msg), "Pronto na Home: %s", fwd_name.c_str());
            } else {
                char info[512];
                snprintf(info, sizeof(info), "Extraído em: %s (disponível no Homebrew Menu)", xres.target_dir);
                wait_modal("Port extraído (sem forwarder na Home)", info, fwd_err.c_str(), false);
                snprintf(g_status_msg, sizeof(g_status_msg), "Extraído: %s", item->name);
            }
        } else {
            g_installed_db.upsert(rec);
            g_installed_db.save(INSTALLED_DB_PATH);
            char info[448];
            snprintf(info, sizeof(info), "Extraído em: %s (%u arquivos)", xres.target_dir, xres.files_extracted);
            wait_modal("Pacote extraído com sucesso!", info, "Arquivo temporário removido.", false);
            snprintf(g_status_msg, sizeof(g_status_msg), "Extraído: %s", item->name);
        }
    } else if (has_extension_ci(item->name, ".nsp")) {
        std::string nsp_err;
        uint64_t tid = 0;
        bool nsp_ok = installNspToHome(
            dl_path,
            [](int step, int total, const std::string& lbl) {
                double pct = (total > 0) ? (static_cast<double>(step) * 100.0 / total) : 0.0;
                draw_modal("Etapa 2/2 — Instalando NSP na Home...", lbl.c_str(),
                           "Registrando título no menu HOME do Switch...", pct, COL_GREEN, "");
            },
            tid, nsp_err);

        if (nsp_ok) {
            unlink(dl_path);
            rec.title_id = tid;
            g_installed_db.upsert(rec);
            g_installed_db.save(INSTALLED_DB_PATH);
            wait_modal("Instalado na Home do Switch!", item->name,
                       "NSP temporário removido. Volte para a Home para jogar!", false);
            snprintf(g_status_msg, sizeof(g_status_msg), "Instalado na Home: %s", item->name);
        } else {
            wait_modal("Erro ao instalar NSP", nsp_err.c_str(),
                       "Arquivo mantido em /switch/SwitchNaMaoPorts/downloads/", true);
            snprintf(g_status_msg, sizeof(g_status_msg), "Erro NSP: %s", nsp_err.c_str());
        }
    } else if (has_extension_ci(item->name, ".nro")) {
        char base[192];
        strncpy(base, item->name, sizeof(base) - 1);
        base[sizeof(base) - 1] = '\0';
        char *dot = strrchr(base, '.');
        if (dot && dot != base) *dot = '\0';

        char dir_path[320];
        snprintf(dir_path, sizeof(dir_path), "sdmc:/switch/%s", base);
        ensure_dir_recursive(dir_path);

        char final_path[512];
        snprintf(final_path, sizeof(final_path), "%s/%s", dir_path, item->name);
        unlink(final_path);
        if (rename(dl_path, final_path) != 0) {
            wait_modal("Erro ao mover .nro", strerror(errno), dl_path, true);
            return;
        }
        rec.files.push_back(final_path);

        std::string fwd_name, fwd_err;
        uint64_t tid = 0;
        bool fwd_ok = installNroForwarderToHome(
            final_path,
            [](int step, int total, const std::string& lbl) {
                double pct = (total > 0) ? (static_cast<double>(step) * 100.0 / total) : 0.0;
                draw_modal("Etapa 3/3 — Criando ícone na Home...", lbl.c_str(),
                           "Instalando forwarder no menu HOME do Switch...", pct, COL_GREEN, "");
            },
            fwd_name, tid, fwd_err);
        rec.title_id = fwd_ok ? tid : 0;
        g_installed_db.upsert(rec);
        g_installed_db.save(INSTALLED_DB_PATH);

        if (fwd_ok) {
            wait_modal("Pronto para jogar na Home!", fwd_name.c_str(),
                       "Volte para o menu HOME do Switch para abrir direto.", false);
            snprintf(g_status_msg, sizeof(g_status_msg), "Instalado na Home: %s", fwd_name.c_str());
        } else {
            wait_modal("Port (.nro) instalado no Homebrew Menu", final_path, fwd_err.c_str(), false);
        }
    } else {
        char info[560];
        snprintf(info, sizeof(info), "Salvo em: %s", dl_path);
        wait_modal("Download concluído!", info,
                   "Formato não suportado para extração automática (use ZIP/RAR/NSP/NRO).", false);
        snprintf(g_status_msg, sizeof(g_status_msg), "Baixado: %s", item->name);
    }
}

int main(int argc, char **argv) {
    if (argc > 0 && argv[0] && argv[0][0] != '\0') {
        g_self_nro_path = argv[0];
    }

    romfsInit();
    gfx_init();
    // High-throughput BSD socket config (1 MB TCP RX / 2 MB max, 8x efficiency) for max Wi-Fi speed
    static const SocketInitConfig sock_cfg = {
        .tcp_tx_buf_size     = 0x40000,
        .tcp_rx_buf_size     = 0x100000,
        .tcp_tx_buf_max_size = 0x80000,
        .tcp_rx_buf_max_size = 0x200000,
        .udp_tx_buf_size     = 0x2400,
        .udp_rx_buf_size     = 0xA500,
        .sb_efficiency       = 8,
        .num_bsd_sessions    = 3,
        .bsd_service_type    = BsdServiceType_User,
    };
    socketInitialize(&sock_cfg);
    gofile_global_init();
    gfx_image_load_mem(&g_logo, logo_bin, (int)logo_bin_size);
    g_installed_db.load(INSTALLED_DB_PATH);

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);

    AppletType at = appletGetAppletType();
    g_is_applet_mode = (at != AppletType_Application && at != AppletType_SystemApplication);

    memset(&g_nav_stack[0], 0, sizeof(NavFrame));
    strncpy(g_nav_stack[0].id, GOFILE_ROOT_CONTENT_ID, sizeof(g_nav_stack[0].id) - 1);
    strncpy(g_nav_stack[0].name, "Port", sizeof(g_nav_stack[0].name) - 1);

    // Non-blocking quick check for new GitHub Release
    draw_modal("Iniciando Switch Na Mão Ports...", "Verificando atualizações no GitHub...", "", -1.0, COL_BORDER_SEL, "");
    checkGithubSelfUpdate(GITHUB_OWNER_REPO, APP_CUR_VERSION, g_self_update);

    load_current_folder(false);
    draw_listing();

    while (appletMainLoop()) {
        padUpdate(&g_pad);
        u64 kDown = padGetButtonsDown(&g_pad);

        if (kDown & HidNpadButton_Plus) break;

        NavFrame *cur = &g_nav_stack[g_nav_depth];
        bool redraw = false;

        if (kDown & HidNpadButton_AnyUp) {
            if (g_listing.count > 0) {
                cur->cursor = (cur->cursor == 0) ? (g_listing.count - 1) : (cur->cursor - 1);
                redraw = true;
            }
        } else if (kDown & HidNpadButton_AnyDown) {
            if (g_listing.count > 0) {
                cur->cursor = (cur->cursor + 1) % g_listing.count;
                redraw = true;
            }
        } else if (kDown & HidNpadButton_L) {
            if (g_listing.count > 0) {
                cur->cursor = (cur->cursor >= 10) ? (cur->cursor - 10) : 0;
                redraw = true;
            }
        } else if (kDown & HidNpadButton_R) {
            if (g_listing.count > 0) {
                cur->cursor = (cur->cursor + 10 < g_listing.count) ? (cur->cursor + 10) : (g_listing.count - 1);
                redraw = true;
            }
        } else if (kDown & HidNpadButton_ZL) {
            g_sort_mode = static_cast<SortMode>((static_cast<int>(g_sort_mode) + 1) % 4);
            sort_current_listing();
            cur->cursor = 0;
            cur->scroll = 0;
            snprintf(g_status_msg, sizeof(g_status_msg), "Ordenação: %s", sort_mode_label(g_sort_mode));
            redraw = true;
        } else if (kDown & HidNpadButton_ZR) {
            if (g_self_update.available) {
                std::string uerr;
                bool ok = applyGithubSelfUpdate(
                    g_self_update, g_self_nro_path,
                    [](uint64_t dl, uint64_t tot) {
                        double pct = (tot > 0) ? (static_cast<double>(dl) * 100.0 / tot) : 0.0;
                        draw_modal("Atualizando Switch Na Mão Ports...",
                                   ("Baixando versão " + g_self_update.latest_version).c_str(),
                                   g_self_nro_path.c_str(), pct, COL_GREEN, "");
                    },
                    uerr);
                if (ok) {
                    wait_modal("Atualização instalada!",
                               ("Versão " + g_self_update.latest_version + " pronta!").c_str(),
                               "Feche (+) e abra novamente o Switch Na Mão Ports.", false);
                    g_self_update.available = false;
                } else {
                    wait_modal("Erro no auto-update", uerr.c_str(), "", true);
                }
                redraw = true;
            } else {
                draw_modal("Verificando atualizações...", "Consultando github.com/" GITHUB_OWNER_REPO "...", "", -1.0, COL_BORDER_SEL, "");
                checkGithubSelfUpdate(GITHUB_OWNER_REPO, APP_CUR_VERSION, g_self_update);
                snprintf(g_status_msg, sizeof(g_status_msg),
                         g_self_update.available ? "Nova versão %s disponível! Aperte [ZR]." : "Você já está na última versão (v%s).",
                         g_self_update.available ? g_self_update.latest_version.c_str() : APP_CUR_VERSION);
                redraw = true;
            }
        } else if (kDown & HidNpadButton_Minus) {
            open_installed_manager();
            redraw = true;
        } else if (kDown & HidNpadButton_X) {
            load_current_folder(true);
            redraw = true;
        } else if (kDown & HidNpadButton_Y) {
            g_protect_configs = !g_protect_configs;
            snprintf(g_status_msg, sizeof(g_status_msg), "Proteção .ini/.sav: %s",
                     g_protect_configs ? "ATIVADA (preserva saves/configs)" : "DESATIVADA (sobrescreve tudo)");
            redraw = true;
        } else if (kDown & HidNpadButton_B) {
            if (g_nav_depth > 0) {
                g_nav_depth--;
                load_current_folder(false);
                redraw = true;
            }
        } else if (kDown & HidNpadButton_A) {
            if (g_listing.count > 0 && cur->cursor < g_listing.count) {
                const GofileItem *it = &g_listing.items[cur->cursor];
                if (it->is_folder) {
                    if (g_nav_depth + 1 < MAX_NAV_DEPTH) {
                        g_nav_depth++;
                        memset(&g_nav_stack[g_nav_depth], 0, sizeof(NavFrame));
                        snprintf(g_nav_stack[g_nav_depth].id, sizeof(g_nav_stack[g_nav_depth].id), "%s", it->id);
                        snprintf(g_nav_stack[g_nav_depth].name, sizeof(g_nav_stack[g_nav_depth].name), "%s", it->name);
                        load_current_folder(false);
                        redraw = true;
                    }
                } else {
                    handle_download_item(it);
                    redraw = true;
                }
            }
        }

        if (redraw) {
            draw_listing();
        }
        svcSleepThread(16000000ULL);
    }

    gofile_free_listing(&g_listing);
    gfx_image_free(&g_logo);
    gofile_global_cleanup();
    socketExit();
    gfx_exit();
    romfsExit();
    return 0;
}

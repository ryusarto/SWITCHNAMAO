#include "gofile.h"
#include "zip_extract.h"
#include "rar_extract.hpp"
#include "gfx.h"
#include "home_installer.hpp"
#include "logo_bin.h"

#include <switch.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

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

typedef struct {
    char id[GOFILE_MAX_ID];
    char name[GOFILE_MAX_NAME];
    size_t cursor;
    size_t scroll;
} NavFrame;

static PadState g_pad;
static NavFrame g_nav_stack[MAX_NAV_DEPTH];
static int g_nav_depth = 0;
static GofileListing g_listing = {};
static ExtractMode g_extract_mode = EXTRACT_MODE_AUTO;
static char g_status_msg[256] = "Pronto";
static bool g_is_applet_mode = false;
static GfxImage g_logo = {};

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

static const char *extract_mode_label(ExtractMode m) {
    switch (m) {
        case EXTRACT_MODE_AUTO:       return "Auto + Home";
        case EXTRACT_MODE_SWITCH_DIR: return "/switch/ + Home";
        case EXTRACT_MODE_SD_ROOT:    return "Raiz SD + Home";
        default:                      return "Auto + Home";
    }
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
    gfx_text(104, 18, 24.0f, COL_TEXT, "Switch Na Mão Ports");
    char sd_str[48], free_s[24];
    format_bytes(get_sd_free_bytes(), free_s, sizeof(free_s));
    snprintf(sd_str, sizeof(sd_str), "SD livre: %s", free_s);
    int sdw = gfx_text_width(sd_str, 17.0f);
    gfx_rounded_rect(GFX_W - sdw - 52, 16, sdw + 28, 30, 15, COL_CARD);
    gfx_rounded_rect_outline(GFX_W - sdw - 52, 16, sdw + 28, 30, 15, 1, COL_BORDER);
    gfx_text(GFX_W - sdw - 38, 22, 17.0f, COL_MUTED, sd_str);

    if (g_is_applet_mode) {
        const char *warn = "Applet Mode (segure R num jogo)";
        int ww = gfx_text_width(warn, 15.0f);
        int wx = GFX_W - sdw - ww - 90;
        gfx_rounded_rect(wx, 18, ww + 24, 26, 13, gfx_rgb(127, 29, 29));
        gfx_text(wx + 12, 23, 15.0f, gfx_rgb(254, 202, 202), warn);
    }

    // Hero Folder Card
    int cx = 104, cy = 62, cw = GFX_W - 132, ch = 84;
    gfx_rounded_rect(cx, cy, cw, ch, 12, COL_CARD);
    gfx_rounded_rect_outline(cx, cy, cw, ch, 12, 1, COL_BORDER);

    gfx_rounded_rect(cx + 18, cy + 16, 48, 48, 10, COL_BG);
    gfx_icon_folder(cx + 30, cy + 28, 24, COL_AMBER);

    const char *fname = g_listing.folder_name[0] ? g_listing.folder_name : "Port";
    gfx_text_clipped(cx + 80, cy + 14, 520, 22.0f, COL_TEXT, fname);

    char sub[128];
    snprintf(sub, sizeof(sub), "gofile.io/d/%s   •   %zu itens   •   WT: %s",
             GOFILE_ROOT_CONTENT_ID, g_listing.count, gofile_get_wt_mode_label());
    gfx_text_clipped(cx + 80, cy + 40, 760, 15.0f, COL_MUTED, sub);

    gfx_rounded_rect(cx + 80, cy + 60, 168, 18, 9, COL_BG);
    gfx_text(cx + 90, cy + 61, 13.0f, COL_GREEN, "Auto-Install na Home");

    char mode_lbl[64];
    snprintf(mode_lbl, sizeof(mode_lbl), "[Y] Modo: %s", extract_mode_label(g_extract_mode));
    int mw = gfx_text_width(mode_lbl, 15.0f);
    gfx_rounded_rect(cx + cw - mw - 36, cy + 26, mw + 22, 32, 8, COL_BTN);
    gfx_rounded_rect_outline(cx + cw - mw - 36, cy + 26, mw + 22, 32, 8, 1, COL_BORDER);
    gfx_text(cx + cw - mw - 25, cy + 33, 15.0f, COL_TEXT, mode_lbl);

    // Toolbar strip
    int ty = 158, th = 40;
    gfx_rounded_rect(cx, ty, cw, th, 10, COL_CARD);
    gfx_rounded_rect_outline(cx, ty, cw, th, 10, 1, COL_BORDER);
    gfx_text_clipped(cx + 18, ty + 11, cw - 300, 16.0f, COL_MUTED, g_status_msg);

    const char *tb_right = "[X] Atualizar   [L/R] Página   [+] Sair";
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
            bool is_nsp = has_extension_ci(it->name, ".nsp");
            bool is_rar = has_extension_ci(it->name, ".rar") || has_extension_ci(it->name, ".7z");
            if (it->is_folder) {
                gfx_icon_folder(lx + 24, ry + 18, 24, COL_AMBER);
            } else if (is_zip) {
                gfx_icon_file(lx + 24, ry + 16, 26, COL_AMBER, true);
            } else if (is_nsp) {
                gfx_icon_file(lx + 24, ry + 16, 26, COL_GREEN, false);
            } else {
                gfx_icon_file(lx + 24, ry + 16, 26, is_rar ? gfx_rgb(168, 181, 200) : COL_MUTED, is_rar);
            }

            gfx_text_clipped(lx + 64, ry + 9, lw - 250, 19.0f, COL_TEXT, it->name);

            char meta[160];
            if (it->is_folder) {
                snprintf(meta, sizeof(meta), "Pasta");
            } else {
                char sz[32], dt[64];
                format_bytes(it->size, sz, sizeof(sz));
                format_date_br(it->create_time, dt, sizeof(dt));
                if (dt[0]) {
                    snprintf(meta, sizeof(meta), "%s   •   %s%s",
                             dt, sz, (it->size >= 4294967295ULL) ? "   •   >4GB FAT32" : "");
                } else {
                    snprintf(meta, sizeof(meta), "%s%s",
                             sz, (it->size >= 4294967295ULL) ? "   •   >4GB FAT32" : "");
                }
            }
            gfx_text_clipped(lx + 64, ry + 34, lw - 250, 15.0f,
                             (it->size >= 4294967295ULL) ? gfx_rgb(251, 191, 36) : COL_MUTED, meta);

            int bw = 126, bh = 32;
            int bx = lx + lw - bw - 22;
            int by = ry + 14;
            gfx_rounded_rect(bx, by, bw, bh, 8, sel ? COL_BTN_SEL : COL_BTN);
            gfx_rounded_rect_outline(bx, by, bw, bh, 8, 1, sel ? COL_BORDER_SEL : COL_BORDER);
            if (!it->is_folder) {
                gfx_icon_download(bx + 12, by + 8, 16, COL_TEXT);
                gfx_text(bx + 34, by + 7, 16.0f, COL_TEXT, "Instalar");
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
        ? "[A] Baixar e Instalar na Home    [B] Voltar pasta    [X] Atualizar    [Y] Modo    [+] Sair"
        : "[A] Baixar e Instalar na Home    [X] Atualizar    [Y] Modo    [L/R] Pular 10    [+] Sair";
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

static bool load_current_folder(bool force_session_refresh) {
    NavFrame *cur = &g_nav_stack[g_nav_depth];
    draw_modal("Conectando ao Gofile...", "Obtendo lista atualizada de gofile.io/d/u743J0",
               "Autenticando sessão e calculando token dinâmico (wt.obf.js)...",
               -1.0, COL_BORDER_SEL, "");

    char err[256] = {0};
    if (force_session_refresh) {
        if (!gofile_ensure_session(true, err, sizeof(err))) {
            snprintf(g_status_msg, sizeof(g_status_msg), "Erro: %s", err);
            return false;
        }
    }

    GofileListing next = {};
    if (!gofile_list_folder(cur->id, &next, err, sizeof(err))) {
        snprintf(g_status_msg, sizeof(g_status_msg), "Erro: %s", err);
        return false;
    }

    gofile_free_listing(&g_listing);
    g_listing = next;
    snprintf(g_status_msg, sizeof(g_status_msg), "%zu itens carregados de %s",
             g_listing.count, g_listing.folder_name);
    return true;
}

typedef struct {
    const char *filename;
    u64 last_draw_tick;
} DlUiState;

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

static void on_zip_progress(uint32_t current, uint32_t total, const char *filename, void *userdata) {
    u64 *last_tick = (u64 *)userdata;
    u64 now = armGetSystemTick();
    if (armTicksToNs(now - *last_tick) < 120000000ULL && current < total) {
        return;
    }
    *last_tick = now;

    double pct = (total > 0) ? ((double)current * 100.0 / (double)total) : 0.0;
    char l1[64];
    snprintf(l1, sizeof(l1), "Arquivo %u de %u (%.0f%%)", current, total, pct);
    draw_modal("Etapa 2/3 — Extraindo arquivos para o SD...", l1, filename ? filename : "", pct, COL_AMBER, "");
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

static void install_single_nro(const char *downloaded_path, const char *filename) {
    char base[192];
    strncpy(base, filename, sizeof(base) - 1);
    base[sizeof(base) - 1] = '\0';
    char *dot = strrchr(base, '.');
    if (dot && dot != base) *dot = '\0';

    char dir_path[320];
    snprintf(dir_path, sizeof(dir_path), "sdmc:/switch/%s", base);
    ensure_dir_recursive(dir_path);

    char final_path[512];
    snprintf(final_path, sizeof(final_path), "%s/%s", dir_path, filename);
    unlink(final_path);

    if (rename(downloaded_path, final_path) != 0) {
        char err[256];
        snprintf(err, sizeof(err), "Erro ao mover .nro: %s", strerror(errno));
        wait_modal("Erro ao instalar .nro", err, downloaded_path, true);
        return;
    }

    std::string fwd_name, fwd_err;
    bool fwd_ok = installNroForwarderToHome(
        final_path,
        [](int step, int total, const std::string& lbl) {
            double pct = (total > 0) ? (static_cast<double>(step) * 100.0 / total) : 0.0;
            draw_modal("Etapa 3/3 — Criando ícone na Home...", lbl.c_str(),
                       "Instalando forwarder no menu HOME do Switch...", pct, COL_GREEN, "");
        },
        fwd_name, fwd_err);

    if (fwd_ok) {
        char info[512];
        snprintf(info, sizeof(info), "Port '%s' pronto na Home e no Homebrew Menu!", fwd_name.c_str());
        wait_modal("Pronto para jogar na Home!", info,
                   "Volte para o menu HOME do Switch para abrir direto.", false);
        snprintf(g_status_msg, sizeof(g_status_msg), "Instalado na Home: %s", fwd_name.c_str());
    } else {
        char info[512];
        snprintf(info, sizeof(info), "Salvo em: %s", final_path);
        wait_modal("Port (.nro) instalado no Homebrew Menu", info, fwd_err.c_str(), false);
        snprintf(g_status_msg, sizeof(g_status_msg), "Instalado (.nro): %s", filename);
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
    bool is_archive = has_extension_ci(item->name, ".zip") || has_extension_ci(item->name, ".rar");
    uint64_t needed = is_archive ? (item->size * 2) : item->size;
    if (free_bytes > 0 && item->size > 0 && free_bytes < needed) {
        char msg1[128], need_s[32], free_s[32];
        format_bytes(needed, need_s, sizeof(need_s));
        format_bytes(free_bytes, free_s, sizeof(free_s));
        snprintf(msg1, sizeof(msg1), "Livre: %s | Recomendado (download + extração): %s", free_s, need_s);
        wait_modal("Espaço insuficiente no cartão SD", msg1,
                   "Libere espaço no SD antes de baixar este item.", true);
        return;
    }

    char dl_path[512];
    snprintf(dl_path, sizeof(dl_path), "%s/%s", GOFILE_DOWNLOAD_DIR, item->name);

    DlUiState ui = { .filename = item->name, .last_draw_tick = 0 };
    bool cancelled = false;
    char err[256] = {0};

    if (!gofile_download_file(item, dl_path, on_download_progress, &ui, &cancelled, err, sizeof(err))) {
        if (cancelled) {
            snprintf(g_status_msg, sizeof(g_status_msg), "Download cancelado (progresso salvo em .part).");
        } else {
            wait_modal("Erro no download", err, "Tente novamente com [A] ou atualize com [X].", true);
            snprintf(g_status_msg, sizeof(g_status_msg), "Erro: %s", err);
        }
        return;
    }

    if (has_extension_ci(item->name, ".zip") || has_extension_ci(item->name, ".rar")) {
        bool is_rar = has_extension_ci(item->name, ".rar");
        u64 ext_tick = 0;
        ZipExtractResult xres = {};
        bool ext_ok = is_rar
            ? extract_switch_rar(dl_path, item->name, g_extract_mode, on_zip_progress, &ext_tick, &xres, err, sizeof(err))
            : extract_switch_zip(dl_path, item->name, g_extract_mode, on_zip_progress, &ext_tick, &xres, err, sizeof(err));
        if (!ext_ok) {
            wait_modal(is_rar ? "Erro ao extrair RAR" : "Erro ao extrair ZIP", err,
                       "Arquivo mantido em /switch/SwitchNaMaoPorts/downloads/", true);
            snprintf(g_status_msg, sizeof(g_status_msg), "Erro %s: %s", is_rar ? "RAR" : "ZIP", err);
            return;
        }
        unlink(dl_path);

        // Step 3: Make it playable directly on the Switch HOME Menu!
        if (xres.extracted_nsp[0] != '\0') {
            std::string nsp_err;
            bool nsp_ok = installNspToHome(
                xres.extracted_nsp,
                [](int step, int total, const std::string& lbl) {
                    double pct = (total > 0) ? (static_cast<double>(step) * 100.0 / total) : 0.0;
                    draw_modal("Etapa 3/3 — Instalando NSP na Home...", lbl.c_str(),
                               "Registrando jogo/forwarder no menu HOME do Switch...", pct, COL_GREEN, "");
                },
                nsp_err);

            if (nsp_ok) {
                unlink(xres.extracted_nsp); // Clean up temporary .nsp after Home installation
                char info[512];
                snprintf(info, sizeof(info), "Arquivos extraídos em %s + NSP instalado na Home!", xres.target_dir);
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
            bool fwd_ok = installNroForwarderToHome(
                xres.extracted_nro,
                [](int step, int total, const std::string& lbl) {
                    double pct = (total > 0) ? (static_cast<double>(step) * 100.0 / total) : 0.0;
                    draw_modal("Etapa 3/3 — Criando ícone na Home...", lbl.c_str(),
                               "Instalando forwarder no menu HOME do Switch...", pct, COL_GREEN, "");
                },
                fwd_name, fwd_err);

            if (fwd_ok) {
                char info[512];
                snprintf(info, sizeof(info), "Port '%s' extraído e instalado na Home!", fwd_name.c_str());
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
            char info[448];
            snprintf(info, sizeof(info), "Extraído em: %s (%u arquivos)", xres.target_dir, xres.files_extracted);
            wait_modal("Pacote extraído com sucesso!", info,
                       "ZIP temporário removido.", false);
            snprintf(g_status_msg, sizeof(g_status_msg), "Extraído: %s", item->name);
        }
    } else if (has_extension_ci(item->name, ".nsp")) {
        std::string nsp_err;
        bool nsp_ok = installNspToHome(
            dl_path,
            [](int step, int total, const std::string& lbl) {
                double pct = (total > 0) ? (static_cast<double>(step) * 100.0 / total) : 0.0;
                draw_modal("Etapa 2/2 — Instalando NSP na Home...", lbl.c_str(),
                           "Registrando título no menu HOME do Switch...", pct, COL_GREEN, "");
            },
            nsp_err);

        if (nsp_ok) {
            unlink(dl_path);
            wait_modal("Instalado na Home do Switch!", item->name,
                       "NSP temporário removido. Volte para a Home para jogar!", false);
            snprintf(g_status_msg, sizeof(g_status_msg), "Instalado na Home: %s", item->name);
        } else {
            wait_modal("Erro ao instalar NSP", nsp_err.c_str(),
                       "Arquivo mantido em /switch/SwitchNaMaoPorts/downloads/", true);
            snprintf(g_status_msg, sizeof(g_status_msg), "Erro NSP: %s", nsp_err.c_str());
        }
    } else if (has_extension_ci(item->name, ".nro")) {
        install_single_nro(dl_path, item->name);
    } else {
        char info[560];
        snprintf(info, sizeof(info), "Salvo em: %s", dl_path);
        wait_modal("Download concluído!", info,
                   "Formato não suportado para extração automática (use ZIP/RAR/NSP/NRO).", false);
        snprintf(g_status_msg, sizeof(g_status_msg), "Baixado: %s", item->name);
    }
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

    romfsInit();
    gfx_init();
    socketInitializeDefault();
    gofile_global_init();
    gfx_image_load_mem(&g_logo, logo_bin, (int)logo_bin_size);

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);

    AppletType at = appletGetAppletType();
    g_is_applet_mode = (at != AppletType_Application && at != AppletType_SystemApplication);

    memset(&g_nav_stack[0], 0, sizeof(NavFrame));
    strncpy(g_nav_stack[0].id, GOFILE_ROOT_CONTENT_ID, sizeof(g_nav_stack[0].id) - 1);
    strncpy(g_nav_stack[0].name, "Port", sizeof(g_nav_stack[0].name) - 1);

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
        } else if (kDown & HidNpadButton_X) {
            load_current_folder(false);
            redraw = true;
        } else if (kDown & HidNpadButton_Y) {
            g_extract_mode = (ExtractMode)(((int)g_extract_mode + 1) % 3);
            snprintf(g_status_msg, sizeof(g_status_msg), "Modo: %s", extract_mode_label(g_extract_mode));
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

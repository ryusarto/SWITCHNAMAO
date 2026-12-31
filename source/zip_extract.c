#include "zip_extract.h"

#include <minizip/unzip.h>

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

bool ensure_dir_recursive(const char *dir_path) {
    if (!dir_path || !*dir_path) return false;
    char tmp[512];
    strncpy(tmp, dir_path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';

    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }

    char *p = tmp;
    if (strncmp(p, "sdmc:/", 6) == 0) {
        p += 6;
    } else if (*p == '/') {
        p++;
    }

    for (; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
}

bool has_extension_ci(const char *filename, const char *ext) {
    if (!filename || !ext) return false;
    size_t flen = strlen(filename);
    size_t elen = strlen(ext);
    if (flen < elen) return false;
    return strcasecmp(filename + flen - elen, ext) == 0;
}

bool is_protected_config_file(const char *filename) {
    return has_extension_ci(filename, ".ini") ||
           has_extension_ci(filename, ".sav") ||
           has_extension_ci(filename, ".toml") ||
           has_extension_ci(filename, ".cfg") ||
           has_extension_ci(filename, ".json");
}

static uint64_t get_sd_free_for_extract(void) {
    struct statvfs st;
    if (statvfs("sdmc:/", &st) != 0) return 0;
    return (uint64_t)st.f_bavail * (uint64_t)st.f_frsize;
}

static bool is_safe_zip_entry(const char *name) {
    if (!name || !*name) return false;
    if (name[0] == '/' || name[0] == '\\') return false;
    if (strstr(name, "..") != NULL) return false;
    if (strchr(name, ':') != NULL) return false;
    return true;
}

static bool is_macos_junk(const char *entry) {
    if (strncmp(entry, "__MACOSX/", 9) == 0 || strstr(entry, "/__MACOSX/") != NULL) return true;
    const char *base = strrchr(entry, '/');
    base = base ? (base + 1) : entry;
    if (strncmp(base, "._", 2) == 0) return true;
    if (strcmp(base, ".DS_Store") == 0) return true;
    return false;
}

static void strip_extension(const char *name, char *out, size_t out_len) {
    strncpy(out, name, out_len - 1);
    out[out_len - 1] = '\0';
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = '\0';
    for (char *p = out; *p; p++) {
        if (*p == '/' || *p == '\\' || *p == ':' || *p == '*' ||
            *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|') {
            *p = '_';
        }
    }
}

static bool is_sd_root_folder_name(const char *top) {
    return strcasecmp(top, "switch") == 0 ||
           strcasecmp(top, "atmosphere") == 0 ||
           strcasecmp(top, "config") == 0 ||
           strcasecmp(top, "retroarch") == 0 ||
           strcasecmp(top, "roms") == 0 ||
           strcasecmp(top, "bootloader") == 0 ||
           strcasecmp(top, "hbmenu") == 0 ||
           strcasecmp(top, "themes") == 0 ||
           strcasecmp(top, "games") == 0 ||
           strcasecmp(top, "SaltySD") == 0 ||
           strcasecmp(top, "Nintendo") == 0 ||
           strcasecmp(top, "emuMMC") == 0 ||
           strcasecmp(top, "payloads") == 0;
}

static void analyze_zip_layout(unzFile uf,
                               const char *original_name,
                               ExtractMode mode,
                               char *out_base_dir,
                               size_t out_base_len,
                               char *out_strip_prefix,
                               size_t out_strip_len,
                               uint64_t *out_total_uncompressed) {
    out_strip_prefix[0] = '\0';
    uint64_t total_uncomp = 0;

    if (mode == EXTRACT_MODE_SD_ROOT) {
        if (unzGoToFirstFile(uf) == UNZ_OK) {
            do {
                unz_file_info64 info;
                if (unzGetCurrentFileInfo64(uf, &info, NULL, 0, NULL, 0, NULL, 0) == UNZ_OK) {
                    total_uncomp += (uint64_t)info.uncompressed_size;
                }
            } while (unzGoToNextFile(uf) == UNZ_OK);
        }
        if (out_total_uncompressed) *out_total_uncompressed = total_uncomp;
        snprintf(out_base_dir, out_base_len, "sdmc:/");
        return;
    }

    bool has_top_sd_root_dir = false;
    bool all_in_single_top_dir = true;
    char single_top[256] = {0};

    // Second-level inspection (inside single_top/)
    bool second_level_has_sd_root = false;
    bool second_level_has_nsp = false;
    bool any_root_nsp = false;

    if (unzGoToFirstFile(uf) == UNZ_OK) {
        do {
            char entry[512];
            unz_file_info64 info;
            if (unzGetCurrentFileInfo64(uf, &info, entry, sizeof(entry), NULL, 0, NULL, 0) != UNZ_OK) {
                break;
            }
            for (char *q = entry; *q; q++) {
                if (*q == '\\') *q = '/';
            }
            if (!is_safe_zip_entry(entry) || is_macos_junk(entry)) continue;
            total_uncomp += (uint64_t)info.uncompressed_size;

            if (has_extension_ci(entry, ".nsp")) {
                any_root_nsp = true;
            }

            char *slash = strchr(entry, '/');
            if (!slash) {
                all_in_single_top_dir = false;
            } else {
                size_t tlen = (size_t)(slash - entry);
                if (tlen >= sizeof(single_top)) tlen = sizeof(single_top) - 1;
                char top[256];
                memcpy(top, entry, tlen);
                top[tlen] = '\0';

                if (is_sd_root_folder_name(top)) {
                    has_top_sd_root_dir = true;
                }
                if (single_top[0] == '\0') {
                    strcpy(single_top, top);
                } else if (strcmp(single_top, top) != 0) {
                    all_in_single_top_dir = false;
                }

                // Check second level inside top/
                const char *after = slash + 1;
                if (*after != '\0') {
                    if (has_extension_ci(after, ".nsp")) {
                        second_level_has_nsp = true;
                    }
                    const char *slash2 = strchr(after, '/');
                    if (slash2) {
                        size_t l2 = (size_t)(slash2 - after);
                        if (l2 > 0 && l2 < 128) {
                            char sub[128];
                            memcpy(sub, after, l2);
                            sub[l2] = '\0';
                            if (is_sd_root_folder_name(sub)) {
                                second_level_has_sd_root = true;
                            }
                        }
                    }
                }
            }
        } while (unzGoToNextFile(uf) == UNZ_OK);
    }

    if (out_total_uncompressed) *out_total_uncompressed = total_uncomp;

    if (mode == EXTRACT_MODE_AUTO) {
        if (has_top_sd_root_dir) {
            // Top level already contains switch/, retroarch/, atmosphere/, etc.
            snprintf(out_base_dir, out_base_len, "sdmc:/");
            return;
        }
        if (all_in_single_top_dir && single_top[0] != '\0') {
            if (second_level_has_sd_root || second_level_has_nsp) {
                // OQB-updater wrapper strip! e.g. "Pokemon Alpha Sapphire/switch/..." -> "sdmc:/switch/..."
                snprintf(out_strip_prefix, out_strip_len, "%s/", single_top);
                snprintf(out_base_dir, out_base_len, "sdmc:/");
                return;
            }
            // Single folder port like "MyPort/MyPort.nro" -> "sdmc:/switch/MyPort/MyPort.nro"
            snprintf(out_base_dir, out_base_len, "sdmc:/switch");
            return;
        }
        if (any_root_nsp) {
            // Loose files + NSP at root -> extract to sdmc:/switch/<zip>/ (NSP gets installed & deleted)
            char folder[192];
            strip_extension(original_name, folder, sizeof(folder));
            snprintf(out_base_dir, out_base_len, "sdmc:/switch/%s", folder);
            return;
        }
    }

    // Default / EXTRACT_MODE_SWITCH_DIR
    if (all_in_single_top_dir && single_top[0] != '\0' && !has_top_sd_root_dir) {
        snprintf(out_base_dir, out_base_len, "sdmc:/switch");
    } else {
        char folder[192];
        strip_extension(original_name, folder, sizeof(folder));
        snprintf(out_base_dir, out_base_len, "sdmc:/switch/%s", folder);
    }
}

bool extract_switch_zip(const char *zip_path,
                        const char *original_name,
                        ExtractMode mode,
                        bool protect_configs,
                        ZipProgressCb progress_cb,
                        ZipFileRecordedCb recorded_cb,
                        void *userdata,
                        ZipExtractResult *out_result,
                        char *err_buf,
                        size_t err_len) {
    if (out_result) memset(out_result, 0, sizeof(*out_result));

    unzFile uf = unzOpen64(zip_path);
    if (!uf) {
        snprintf(err_buf, err_len, "Falha ao abrir ZIP (arquivo corrompido ou formato invalido)");
        return false;
    }

    unz_global_info64 ginfo;
    if (unzGetGlobalInfo64(uf, &ginfo) != UNZ_OK) {
        unzClose(uf);
        snprintf(err_buf, err_len, "Falha ao ler cabecalho do ZIP");
        return false;
    }

    char base_dir[384] = {0};
    char strip_prefix[256] = {0};
    uint64_t total_uncomp = 0;
    analyze_zip_layout(uf, original_name, mode, base_dir, sizeof(base_dir), strip_prefix, sizeof(strip_prefix), &total_uncomp);

    // Real uncompressed space check (+10% margin) before extracting
    uint64_t free_sd = get_sd_free_for_extract();
    uint64_t needed_sd = total_uncomp + (total_uncomp / 10);
    if (free_sd > 0 && total_uncomp > 0 && free_sd < needed_sd) {
        unzClose(uf);
        snprintf(err_buf, err_len, "Espaco insuficiente! Necessario %.1f MB descomprimidos (livre: %.1f MB)",
                 (double)needed_sd / (1024.0 * 1024.0), (double)free_sd / (1024.0 * 1024.0));
        return false;
    }

    if (out_result) {
        snprintf(out_result->target_dir, sizeof(out_result->target_dir), "%s", base_dir);
        snprintf(out_result->stripped_wrapper, sizeof(out_result->stripped_wrapper), "%s", strip_prefix);
        out_result->total_uncompressed = total_uncomp;
    }

    if (strcmp(base_dir, "sdmc:/") != 0) {
        ensure_dir_recursive(base_dir);
    }

    if (unzGoToFirstFile(uf) != UNZ_OK) {
        unzClose(uf);
        snprintf(err_buf, err_len, "ZIP vazio");
        return false;
    }

    const size_t buf_size = 128 * 1024;
    unsigned char *buf = (unsigned char *)malloc(buf_size);
    if (!buf) {
        unzClose(uf);
        snprintf(err_buf, err_len, "Sem memoria para extracao (use Full RAM segurando R)");
        return false;
    }

    size_t strip_len = strlen(strip_prefix);
    uint32_t current = 0;
    uint32_t total = (uint32_t)ginfo.number_entry;
    bool ok = true;

    do {
        current++;
        char raw_entry[512];
        unz_file_info64 info;
        if (unzGetCurrentFileInfo64(uf, &info, raw_entry, sizeof(raw_entry), NULL, 0, NULL, 0) != UNZ_OK) {
            snprintf(err_buf, err_len, "Erro ao ler entrada #%u do ZIP", current);
            ok = false;
            break;
        }

        for (char *q = raw_entry; *q; q++) {
            if (*q == '\\') *q = '/';
        }

        if (!is_safe_zip_entry(raw_entry) || is_macos_junk(raw_entry)) {
            continue;
        }

        const char *entry = raw_entry;
        if (strip_len > 0 && strncmp(raw_entry, strip_prefix, strip_len) == 0) {
            entry = raw_entry + strip_len;
        }
        if (*entry == '\0') {
            continue;
        }

        if (progress_cb) {
            if (!progress_cb(current, total, entry, userdata)) {
                snprintf(err_buf, err_len, "Extracao cancelada pelo usuario");
                ok = false;
                break;
            }
        }

        char full_path[768];
        if (strcmp(base_dir, "sdmc:/") == 0) {
            snprintf(full_path, sizeof(full_path), "sdmc:/%s", entry);
        } else {
            snprintf(full_path, sizeof(full_path), "%s/%s", base_dir, entry);
        }

        size_t elen = strlen(entry);
        if (elen > 0 && entry[elen - 1] == '/') {
            ensure_dir_recursive(full_path);
            continue;
        }

        char *last_slash = strrchr(full_path, '/');
        if (last_slash) {
            *last_slash = '\0';
            ensure_dir_recursive(full_path);
            *last_slash = '/';
        }

        // Protect existing .ini/.sav/.toml/.cfg/.json on updates
        if (protect_configs && is_protected_config_file(full_path)) {
            struct stat st_exist;
            if (stat(full_path, &st_exist) == 0) {
                if (out_result) out_result->skipped_configs++;
                continue;
            }
        }

        if (unzOpenCurrentFile(uf) != UNZ_OK) {
            snprintf(err_buf, err_len, "Erro ao abrir entrada %s no ZIP", entry);
            ok = false;
            break;
        }

        FILE *out = fopen(full_path, "wb");
        if (!out) {
            unzCloseCurrentFile(uf);
            snprintf(err_buf, err_len, "Erro ao criar %s no SD: %s", entry, strerror(errno));
            ok = false;
            break;
        }
        char *out_buf = (char *)malloc(1024 * 1024);
        if (out_buf) setvbuf(out, out_buf, _IOFBF, 1024 * 1024);

        int nread = 0;
        while ((nread = unzReadCurrentFile(uf, buf, (unsigned int)buf_size)) > 0) {
            if (fwrite(buf, 1, (size_t)nread, out) != (size_t)nread) {
                snprintf(err_buf, err_len, "Erro ao gravar %s (SD cheio?)", entry);
                ok = false;
                break;
            }
            if (progress_cb && !progress_cb(current, total, entry, userdata)) {
                snprintf(err_buf, err_len, "Extracao cancelada pelo usuario");
                ok = false;
                break;
            }
        }

        if (nread < 0) {
            snprintf(err_buf, err_len, "Erro de descompressao em %s", entry);
            ok = false;
        }

        fclose(out);
        free(out_buf);
        unzCloseCurrentFile(uf);
        if (!ok) {
            unlink(full_path);
            break;
        }

        if (recorded_cb && !has_extension_ci(full_path, ".nsp")) {
            recorded_cb(full_path, userdata);
        }

        if (out_result) {
            out_result->files_extracted++;
            // Track extracted .nro (prefer /switch/ path)
            if (has_extension_ci(full_path, ".nro")) {
                bool is_in_switch = (strncmp(full_path, "sdmc:/switch/", 13) == 0);
                if (out_result->extracted_nro[0] == '\0' ||
                    (is_in_switch && strncmp(out_result->extracted_nro, "sdmc:/switch/", 13) != 0)) {
                    snprintf(out_result->extracted_nro, sizeof(out_result->extracted_nro), "%s", full_path);
                }
            }
            // Track extracted .nsp (forwarder / port NSP)
            if (has_extension_ci(full_path, ".nsp")) {
                if (out_result->extracted_nsp[0] == '\0') {
                    snprintf(out_result->extracted_nsp, sizeof(out_result->extracted_nsp), "%s", full_path);
                }
            }
        }
    } while (unzGoToNextFile(uf) == UNZ_OK);

    free(buf);
    unzClose(uf);
    return ok;
}

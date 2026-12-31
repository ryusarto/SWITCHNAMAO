#include "rar_extract.hpp"

#include <cstdint>
#ifndef _UNIX
#define _UNIX
#endif
#ifndef CALLBACK
#define CALLBACK
#endif
#ifndef PASCAL
#define PASCAL
#endif
typedef void* HANDLE;
typedef unsigned int UINT;
typedef intptr_t LPARAM;
#include "unrar/dll.hpp"

#include <cstdio>
#include <cstring>
#include <strings.h>
#include <string>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

namespace {

bool isSafeEntry(const std::string& name) {
    if (name.empty()) return false;
    if (name[0] == '/' || name[0] == '\\') return false;
    if (name.find("..") != std::string::npos) return false;
    if (name.find(':') != std::string::npos) return false;
    return true;
}

bool isMacosJunk(const std::string& entry) {
    if (entry.rfind("__MACOSX/", 0) == 0 || entry.find("/__MACOSX/") != std::string::npos) return true;
    auto pos = entry.find_last_of('/');
    std::string base = (pos == std::string::npos) ? entry : entry.substr(pos + 1);
    if (base.rfind("._", 0) == 0 || base == ".DS_Store") return true;
    return false;
}

bool isSdRootFolderName(const std::string& top) {
    return strcasecmp(top.c_str(), "switch") == 0 ||
           strcasecmp(top.c_str(), "atmosphere") == 0 ||
           strcasecmp(top.c_str(), "config") == 0 ||
           strcasecmp(top.c_str(), "retroarch") == 0 ||
           strcasecmp(top.c_str(), "roms") == 0 ||
           strcasecmp(top.c_str(), "bootloader") == 0 ||
           strcasecmp(top.c_str(), "hbmenu") == 0 ||
           strcasecmp(top.c_str(), "themes") == 0 ||
           strcasecmp(top.c_str(), "games") == 0 ||
           strcasecmp(top.c_str(), "SaltySD") == 0 ||
           strcasecmp(top.c_str(), "Nintendo") == 0 ||
           strcasecmp(top.c_str(), "emuMMC") == 0 ||
           strcasecmp(top.c_str(), "payloads") == 0;
}

std::string sanitizeFolderName(const char* original_name) {
    std::string out = original_name ? original_name : "port";
    auto dot = out.find_last_of('.');
    if (dot != std::string::npos && dot > 0) out.resize(dot);
    for (char& c : out) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            c = '_';
        }
    }
    return out.empty() ? "port" : out;
}

std::string normalizePath(const char* raw) {
    std::string s = raw ? raw : "";
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    return s;
}

void analyzeRarEntries(const std::vector<std::string>& entries,
                       const char* original_name,
                       ExtractMode mode,
                       std::string& out_base_dir,
                       std::string& out_strip_prefix) {
    out_strip_prefix.clear();

    if (mode == EXTRACT_MODE_SD_ROOT) {
        out_base_dir = "sdmc:/";
        return;
    }

    bool has_top_sd_root_dir = false;
    bool all_in_single_top_dir = !entries.empty();
    std::string single_top;
    bool second_level_has_sd_root = false;
    bool second_level_has_nsp = false;
    bool any_root_nsp = false;

    for (const auto& entry : entries) {
        if (has_extension_ci(entry.c_str(), ".nsp")) {
            any_root_nsp = true;
        }
        auto slash = entry.find('/');
        if (slash == std::string::npos) {
            all_in_single_top_dir = false;
        } else {
            std::string top = entry.substr(0, slash);
            if (isSdRootFolderName(top)) {
                has_top_sd_root_dir = true;
            }
            if (single_top.empty()) {
                single_top = top;
            } else if (single_top != top) {
                all_in_single_top_dir = false;
            }

            std::string after = entry.substr(slash + 1);
            if (!after.empty()) {
                if (has_extension_ci(after.c_str(), ".nsp")) {
                    second_level_has_nsp = true;
                }
                auto slash2 = after.find('/');
                if (slash2 != std::string::npos && slash2 > 0) {
                    if (isSdRootFolderName(after.substr(0, slash2))) {
                        second_level_has_sd_root = true;
                    }
                }
            }
        }
    }

    if (mode == EXTRACT_MODE_AUTO) {
        if (has_top_sd_root_dir) {
            out_base_dir = "sdmc:/";
            return;
        }
        if (all_in_single_top_dir && !single_top.empty()) {
            if (second_level_has_sd_root || second_level_has_nsp) {
                out_strip_prefix = single_top + "/";
                out_base_dir = "sdmc:/";
                return;
            }
            out_base_dir = "sdmc:/switch";
            return;
        }
        if (any_root_nsp) {
            out_base_dir = "sdmc:/switch/" + sanitizeFolderName(original_name);
            return;
        }
    }

    if (all_in_single_top_dir && !single_top.empty() && !has_top_sd_root_dir) {
        out_base_dir = "sdmc:/switch";
    } else {
        out_base_dir = "sdmc:/switch/" + sanitizeFolderName(original_name);
    }
}

struct RarCbState {
    ZipProgressCb cb = nullptr;
    void *userdata = nullptr;
    uint64_t bytes_done = 0;
    uint64_t total_bytes = 0;
    uint64_t last_cb_bytes = 0;
    std::string current_label;
    bool cancelled = false;
};

static int PASCAL unrar_progress_callback(UINT msg, LPARAM user_data, LPARAM p1, LPARAM p2) {
    (void)p1;
    auto *st = reinterpret_cast<RarCbState *>(user_data);
    if (!st) return 1;
    if (msg == UCM_PROCESSDATA && p2 > 0) {
        st->bytes_done += static_cast<uint64_t>(p2);
        // Report every 256 KB so progress bar is smooth and [B] cancels immediately
        if (st->cb && (st->bytes_done - st->last_cb_bytes >= 262144ULL || st->bytes_done >= st->total_bytes)) {
            st->last_cb_bytes = st->bytes_done;
            uint32_t permille = (st->total_bytes > 0)
                ? static_cast<uint32_t>((st->bytes_done * 1000ULL) / st->total_bytes)
                : 0;
            if (permille > 1000) permille = 1000;
            if (!st->cb(permille, 1000, st->current_label.c_str(), st->userdata)) {
                st->cancelled = true;
                return -1; // Abort RARProcessFile immediately!
            }
        }
    }
    return 1;
}

} // namespace

bool extract_switch_rar(const char *rar_path,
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

    // Pass 1: List all entries to analyze layout & real uncompressed size
    RAROpenArchiveDataEx open_list{};
    open_list.ArcName = const_cast<char*>(rar_path);
    open_list.OpenMode = RAR_OM_LIST;

    HANDLE h_list = RAROpenArchiveEx(&open_list);
    if (!h_list || open_list.OpenResult != 0) {
        if (h_list) RARCloseArchive(h_list);
        snprintf(err_buf, err_len, "Falha ao abrir arquivo RAR (codigo %u)", open_list.OpenResult);
        return false;
    }

    std::vector<std::string> valid_entries;
    uint64_t total_uncomp = 0;
    RARHeaderDataEx hdr{};
    while (RARReadHeaderEx(h_list, &hdr) == 0) {
        bool is_dir = (hdr.Flags & RHDF_DIRECTORY) != 0;
        std::string norm = normalizePath(hdr.FileName);
        if (!is_dir && isSafeEntry(norm) && !isMacosJunk(norm)) {
            valid_entries.push_back(norm);
            total_uncomp += ((uint64_t)hdr.UnpSizeHigh << 32) | (uint64_t)hdr.UnpSize;
        }
        if (RARProcessFile(h_list, RAR_SKIP, nullptr, nullptr) != 0) {
            break;
        }
    }
    RARCloseArchive(h_list);

    if (valid_entries.empty()) {
        snprintf(err_buf, err_len, "Arquivo RAR vazio ou corrompido");
        return false;
    }

    // Real uncompressed space check (+10% margin) before extracting
    struct statvfs stv;
    if (statvfs("sdmc:/", &stv) == 0 && total_uncomp > 0) {
        uint64_t free_sd = (uint64_t)stv.f_bavail * (uint64_t)stv.f_frsize;
        uint64_t needed_sd = total_uncomp + (total_uncomp / 10);
        if (free_sd < needed_sd) {
            snprintf(err_buf, err_len, "Espaco insuficiente! Necessario %.1f MB descomprimidos (livre: %.1f MB)",
                     (double)needed_sd / (1024.0 * 1024.0), (double)free_sd / (1024.0 * 1024.0));
            return false;
        }
    }

    std::string base_dir, strip_prefix;
    analyzeRarEntries(valid_entries, original_name, mode, base_dir, strip_prefix);

    if (out_result) {
        snprintf(out_result->target_dir, sizeof(out_result->target_dir), "%s", base_dir.c_str());
        snprintf(out_result->stripped_wrapper, sizeof(out_result->stripped_wrapper), "%s", strip_prefix.c_str());
        out_result->total_uncompressed = total_uncomp;
    }

    if (base_dir != "sdmc:/") {
        ensure_dir_recursive(base_dir.c_str());
    }

    // Pass 2: Extract entries directly to their resolved Switch SD paths
    RAROpenArchiveDataEx open_ext{};
    open_ext.ArcName = const_cast<char*>(rar_path);
    open_ext.OpenMode = RAR_OM_EXTRACT;

    HANDLE h_ext = RAROpenArchiveEx(&open_ext);
    if (!h_ext || open_ext.OpenResult != 0) {
        if (h_ext) RARCloseArchive(h_ext);
        snprintf(err_buf, err_len, "Falha ao abrir RAR para extracao (codigo %u)", open_ext.OpenResult);
        return false;
    }

    uint32_t total = static_cast<uint32_t>(valid_entries.size());
    uint32_t current = 0;
    bool ok = true;

    RarCbState rcb;
    rcb.cb = progress_cb;
    rcb.userdata = userdata;
    rcb.total_bytes = total_uncomp;
    RARSetCallback(h_ext, unrar_progress_callback, reinterpret_cast<LPARAM>(&rcb));

    while (RARReadHeaderEx(h_ext, &hdr) == 0) {
        bool is_dir = (hdr.Flags & RHDF_DIRECTORY) != 0;
        std::string norm = normalizePath(hdr.FileName);

        if (is_dir || !isSafeEntry(norm) || isMacosJunk(norm)) {
            RARProcessFile(h_ext, RAR_SKIP, nullptr, nullptr);
            continue;
        }

        std::string entry = norm;
        if (!strip_prefix.empty() && entry.rfind(strip_prefix, 0) == 0) {
            entry = entry.substr(strip_prefix.size());
        }
        if (entry.empty()) {
            RARProcessFile(h_ext, RAR_SKIP, nullptr, nullptr);
            continue;
        }

        current++;
        char label_buf[320];
        snprintf(label_buf, sizeof(label_buf), "[%u/%u] %s", current, total, entry.c_str());
        rcb.current_label = label_buf;

        if (progress_cb) {
            uint32_t permille = (total_uncomp > 0)
                ? static_cast<uint32_t>((rcb.bytes_done * 1000ULL) / total_uncomp)
                : ((total > 0) ? (current * 1000U / total) : 0);
            if (!progress_cb(permille, 1000, rcb.current_label.c_str(), userdata)) {
                snprintf(err_buf, err_len, "Extracao cancelada pelo usuario");
                ok = false;
                break;
            }
        }

        std::string full_path = (base_dir == "sdmc:/")
            ? ("sdmc:/" + entry)
            : (base_dir + "/" + entry);

        auto last_slash = full_path.find_last_of('/');
        if (last_slash != std::string::npos) {
            ensure_dir_recursive(full_path.substr(0, last_slash).c_str());
        }

        // Protect existing .ini/.sav/.toml/.cfg/.json on updates
        if (protect_configs && is_protected_config_file(full_path.c_str())) {
            struct stat st_exist;
            if (stat(full_path.c_str(), &st_exist) == 0) {
                rcb.bytes_done += ((uint64_t)hdr.UnpSizeHigh << 32) | (uint64_t)hdr.UnpSize;
                RARProcessFile(h_ext, RAR_SKIP, nullptr, nullptr);
                if (out_result) out_result->skipped_configs++;
                continue;
            }
        }

        int rc = RARProcessFile(h_ext, RAR_EXTRACT, nullptr, const_cast<char*>(full_path.c_str()));
        if (rcb.cancelled) {
            unlink(full_path.c_str());
            snprintf(err_buf, err_len, "Extracao cancelada pelo usuario");
            ok = false;
            break;
        }
        if (rc != 0) {
            unlink(full_path.c_str());
            snprintf(err_buf, err_len, "Erro ao extrair %s (RAR codigo %d)", entry.c_str(), rc);
            ok = false;
            break;
        }

        if (recorded_cb && !has_extension_ci(full_path.c_str(), ".nsp")) {
            recorded_cb(full_path.c_str(), userdata);
        }

        if (out_result) {
            out_result->files_extracted++;
            if (has_extension_ci(full_path.c_str(), ".nro")) {
                bool is_in_switch = (full_path.rfind("sdmc:/switch/", 0) == 0);
                if (out_result->extracted_nro[0] == '\0' ||
                    (is_in_switch && strncmp(out_result->extracted_nro, "sdmc:/switch/", 13) != 0)) {
                    snprintf(out_result->extracted_nro, sizeof(out_result->extracted_nro), "%s", full_path.c_str());
                }
            }
            if (has_extension_ci(full_path.c_str(), ".nsp")) {
                if (out_result->extracted_nsp[0] == '\0') {
                    snprintf(out_result->extracted_nsp, sizeof(out_result->extracted_nsp), "%s", full_path.c_str());
                }
            }
        }
    }

    RARCloseArchive(h_ext);
    return ok;
}

#ifdef __SWITCH__
#include <grp.h>
#include <pwd.h>
#include <sys/types.h>
extern "C" {
int flock(int, int) { return 0; }
uid_t geteuid(void) { return 0; }
int lchown(const char*, uid_t, gid_t) { return 0; }
struct passwd* getpwnam(const char*) { return nullptr; }
struct group* getgrnam(const char*) { return nullptr; }
}
#endif

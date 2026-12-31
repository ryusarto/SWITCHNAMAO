#include "zip_extract.h"

#include <minizip/unzip.h>
#include <switch.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

// Virtual multi-part reader for >4 GB ZIP archives split into 00, 01, 02... on FAT32!
typedef struct {
    char dir[512];
    int part_count;
    uint64_t part_sizes[64];
    uint64_t part_offsets[65];
    uint64_t total_size;
    uint64_t pos;
    int open_idx;
    FILE *fp;
} SplitZipStream;

static voidpf ZCALLBACK sz_open64(voidpf opaque, const void *filename, int mode) {
    (void)opaque; (void)mode;
    const char *dir = (const char *)filename;
    SplitZipStream *s = (SplitZipStream *)calloc(1, sizeof(SplitZipStream));
    if (!s) return NULL;
    strncpy(s->dir, dir, sizeof(s->dir) - 1);
    s->open_idx = -1;
    uint64_t off = 0;
    for (int i = 0; i < 64; i++) {
        char p[560];
        snprintf(p, sizeof(p), "%s/%02d", dir, i);
        struct stat st;
        if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) break;
        s->part_sizes[i] = (uint64_t)st.st_size;
        s->part_offsets[i] = off;
        off += (uint64_t)st.st_size;
        s->part_count++;
    }
    s->part_offsets[s->part_count] = off;
    s->total_size = off;
    if (s->part_count == 0) {
        free(s);
        return NULL;
    }
    return s;
}

static uLong ZCALLBACK sz_read(voidpf opaque, voidpf stream, void *buf, uLong size) {
    (void)opaque;
    SplitZipStream *s = (SplitZipStream *)stream;
    if (!s || s->pos >= s->total_size || size == 0) return 0;

    uint8_t *dst = (uint8_t *)buf;
    uLong total_read = 0;
    while (total_read < size && s->pos < s->total_size) {
        int idx = 0;
        while (idx + 1 < s->part_count && s->pos >= s->part_offsets[idx + 1]) idx++;
        if (s->open_idx != idx) {
            if (s->fp) fclose(s->fp);
            char p[560];
            snprintf(p, sizeof(p), "%s/%02d", s->dir, idx);
            s->fp = fopen(p, "rb");
            if (!s->fp) break;
            s->open_idx = idx;
        }
        uint64_t rel = s->pos - s->part_offsets[idx];
        fseeko(s->fp, (off_t)rel, SEEK_SET);
        uint64_t avail = s->part_sizes[idx] - rel;
        size_t want = (size - total_read < avail) ? (size - total_read) : (size_t)avail;
        size_t got = fread(dst + total_read, 1, want, s->fp);
        if (got == 0) break;
        total_read += (uLong)got;
        s->pos += got;
    }
    return total_read;
}

static ZPOS64_T ZCALLBACK sz_tell64(voidpf opaque, voidpf stream) {
    (void)opaque;
    SplitZipStream *s = (SplitZipStream *)stream;
    return s ? (ZPOS64_T)s->pos : 0;
}

static long ZCALLBACK sz_seek64(voidpf opaque, voidpf stream, ZPOS64_T offset, int origin) {
    (void)opaque;
    SplitZipStream *s = (SplitZipStream *)stream;
    if (!s) return -1;
    int64_t target = 0;
    if (origin == ZLIB_FILEFUNC_SEEK_SET) target = (int64_t)offset;
    else if (origin == ZLIB_FILEFUNC_SEEK_CUR) target = (int64_t)s->pos + (int64_t)offset;
    else if (origin == ZLIB_FILEFUNC_SEEK_END) target = (int64_t)s->total_size + (int64_t)offset;
    else return -1;
    if (target < 0 || (uint64_t)target > s->total_size) return -1;
    s->pos = (uint64_t)target;
    return 0;
}

static int ZCALLBACK sz_close(voidpf opaque, voidpf stream) {
    (void)opaque;
    SplitZipStream *s = (SplitZipStream *)stream;
    if (!s) return 0;
    if (s->fp) fclose(s->fp);
    free(s);
    return 0;
}

static int ZCALLBACK sz_error(voidpf opaque, voidpf stream) {
    (void)opaque; (void)stream;
    return 0;
}

static unzFile open_zip_auto(const char *zip_path) {
    struct stat st;
    if (stat(zip_path, &st) == 0 && S_ISDIR(st.st_mode)) {
        zlib_filefunc64_def ff;
        memset(&ff, 0, sizeof(ff));
        ff.zopen64_file = sz_open64;
        ff.zread_file = sz_read;
        ff.ztell64_file = sz_tell64;
        ff.zseek64_file = sz_seek64;
        ff.zclose_file = sz_close;
        ff.zerror_file = sz_error;
        return unzOpen2_64(zip_path, &ff);
    }
    return unzOpen64(zip_path);
}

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
    // Skip sdmc:/ prefix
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

static bool is_safe_zip_entry(const char *name) {
    if (!name || !*name) return false;
    if (name[0] == '/' || name[0] == '\\') return false;
    if (strstr(name, "..") != NULL) return false;
    if (strchr(name, ':') != NULL) return false;
    return true;
}

static void strip_extension(const char *name, char *out, size_t out_len) {
    strncpy(out, name, out_len - 1);
    out[out_len - 1] = '\0';
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = '\0';
    // Sanitize characters not valid on FAT32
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
           strcasecmp(top, "hbmenu") == 0;
}

static void decide_extract_base_dir(unzFile uf,
                                    const char *original_name,
                                    ExtractMode mode,
                                    char *out_dir,
                                    size_t out_len) {
    if (mode == EXTRACT_MODE_SD_ROOT) {
        snprintf(out_dir, out_len, "sdmc:/");
        return;
    }

    bool has_sd_root_dir = false;
    bool all_in_single_top_dir = true;
    char single_top[256] = {0};

    if (unzGoToFirstFile(uf) == UNZ_OK) {
        do {
            char entry[512];
            unz_file_info64 info;
            if (unzGetCurrentFileInfo64(uf, &info, entry, sizeof(entry), NULL, 0, NULL, 0) != UNZ_OK) {
                break;
            }
            if (!is_safe_zip_entry(entry)) continue;

            // Normalize backslashes for inspection
            for (char *q = entry; *q; q++) {
                if (*q == '\\') *q = '/';
            }

            char *slash = strchr(entry, '/');
            if (!slash) {
                // File at root of ZIP
                all_in_single_top_dir = false;
            } else {
                size_t tlen = (size_t)(slash - entry);
                if (tlen >= sizeof(single_top)) tlen = sizeof(single_top) - 1;
                char top[256];
                memcpy(top, entry, tlen);
                top[tlen] = '\0';

                if (is_sd_root_folder_name(top)) {
                    has_sd_root_dir = true;
                }
                if (single_top[0] == '\0') {
                    strcpy(single_top, top);
                } else if (strcmp(single_top, top) != 0) {
                    all_in_single_top_dir = false;
                }
            }
        } while (unzGoToNextFile(uf) == UNZ_OK);
    }

    if (mode == EXTRACT_MODE_AUTO && has_sd_root_dir) {
        snprintf(out_dir, out_len, "sdmc:/");
    } else if (all_in_single_top_dir && single_top[0] != '\0') {
        snprintf(out_dir, out_len, "sdmc:/switch");
    } else {
        char folder[192];
        strip_extension(original_name, folder, sizeof(folder));
        snprintf(out_dir, out_len, "sdmc:/switch/%s", folder);
    }
}

bool extract_switch_zip(const char *zip_path,
                        const char *original_name,
                        ExtractMode mode,
                        ZipProgressCb progress_cb,
                        void *userdata,
                        char *out_target_dir,
                        size_t out_target_dir_len,
                        char *err_buf,
                        size_t err_len) {
    unzFile uf = open_zip_auto(zip_path);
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

    char base_dir[384];
    decide_extract_base_dir(uf, original_name, mode, base_dir, sizeof(base_dir));
    if (out_target_dir && out_target_dir_len > 0) {
        strncpy(out_target_dir, base_dir, out_target_dir_len - 1);
        out_target_dir[out_target_dir_len - 1] = '\0';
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

    uint32_t current = 0;
    uint32_t total = (uint32_t)ginfo.number_entry;
    bool ok = true;

    do {
        current++;
        char entry[512];
        unz_file_info64 info;
        if (unzGetCurrentFileInfo64(uf, &info, entry, sizeof(entry), NULL, 0, NULL, 0) != UNZ_OK) {
            snprintf(err_buf, err_len, "Erro ao ler entrada #%u do ZIP", current);
            ok = false;
            break;
        }

        // Normalize backslashes
        for (char *q = entry; *q; q++) {
            if (*q == '\\') *q = '/';
        }

        if (!is_safe_zip_entry(entry)) {
            continue;
        }

        if (progress_cb) {
            progress_cb(current, total, entry, userdata);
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

        // Create parent dir for file
        char *last_slash = strrchr(full_path, '/');
        if (last_slash) {
            *last_slash = '\0';
            ensure_dir_recursive(full_path);
            *last_slash = '/';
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

        int nread = 0;
        while ((nread = unzReadCurrentFile(uf, buf, (unsigned int)buf_size)) > 0) {
            if (fwrite(buf, 1, (size_t)nread, out) != (size_t)nread) {
                snprintf(err_buf, err_len, "Erro ao gravar %s (SD cheio?)", entry);
                ok = false;
                break;
            }
        }

        if (nread < 0) {
            snprintf(err_buf, err_len, "Erro de descompressao em %s", entry);
            ok = false;
        }

        fclose(out);
        unzCloseCurrentFile(uf);
        if (!ok) break;
    } while (unzGoToNextFile(uf) == UNZ_OK);

    free(buf);
    unzClose(uf);
    return ok;
}

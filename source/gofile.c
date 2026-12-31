#include "gofile.h"
#include "zip_extract.h"
#include "duktape.h"

#include <curl/curl.h>
#include <jansson.h>
#include <mbedtls/sha256.h>

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define GOFILE_UA            "Mozilla/5.0 (Nintendo Switch; WifiWebAuthApplet) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
#define GOFILE_LANG          "en-US"
#define GOFILE_FALLBACK_SALT "12af056dacea0b"

typedef struct {
    char *data;
    size_t size;
} MemBuf;

static char g_account_token[256] = {0};
static char *g_wt_js_code = NULL;
static size_t g_wt_js_len = 0;
static int64_t g_server_time_offset = 0;
static bool g_has_server_time = false;
static char g_wt_mode_label[64] = "nao inicializado";

static size_t write_mem_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t total = size * nmemb;
    MemBuf *buf = (MemBuf *)userdata;
    char *next = (char *)realloc(buf->data, buf->size + total + 1);
    if (!next) return 0;
    buf->data = next;
    memcpy(buf->data + buf->size, ptr, total);
    buf->size += total;
    buf->data[buf->size] = '\0';
    return total;
}

static size_t header_date_cb(char *buffer, size_t size, size_t nitems, void *userdata) {
    (void)userdata;
    size_t total = size * nitems;
    if (total > 6 && strncasecmp(buffer, "Date:", 5) == 0) {
        char date_str[128];
        size_t len = total - 5;
        if (len >= sizeof(date_str)) len = sizeof(date_str) - 1;
        memcpy(date_str, buffer + 5, len);
        date_str[len] = '\0';
        char *p = date_str;
        while (*p == ' ' || *p == '\t') p++;
        time_t server_t = curl_getdate(p, NULL);
        if (server_t > 1700000000) {
            time_t local_t = time(NULL);
            g_server_time_offset = (int64_t)server_t - (int64_t)local_t;
            g_has_server_time = true;
        }
    }
    return total;
}

static void setup_common_curl(CURL *curl) {
    curl_easy_setopt(curl, CURLOPT_USERAGENT, GOFILE_UA);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 25L);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_date_cb);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
}

static bool load_file_to_mem(const char *path, char **out_buf, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0 || sz > 2 * 1024 * 1024) {
        fclose(f);
        return false;
    }
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return false;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    *out_buf = buf;
    if (out_len) *out_len = rd;
    return rd > 0;
}

static bool save_mem_to_file(const char *path, const char *data, size_t len) {
    ensure_dir_recursive(GOFILE_BASE_DIR);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    size_t wr = fwrite(data, 1, len, f);
    fclose(f);
    return wr == len;
}

static bool load_cached_token(void) {
    char *buf = NULL;
    size_t len = 0;
    if (!load_file_to_mem(GOFILE_TOKEN_CACHE, &buf, &len)) return false;
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ')) {
        buf[--len] = '\0';
    }
    bool ok = (len >= 8 && len < sizeof(g_account_token));
    if (ok) {
        strncpy(g_account_token, buf, sizeof(g_account_token) - 1);
        g_account_token[sizeof(g_account_token) - 1] = '\0';
    }
    free(buf);
    return ok;
}

static bool fetch_new_guest_token(char *err_buf, size_t err_len) {
    CURL *curl = curl_easy_init();
    if (!curl) {
        snprintf(err_buf, err_len, "Falha ao inicializar libcurl");
        return false;
    }

    MemBuf mem = {0};
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Origin: https://gofile.io");
    headers = curl_slist_append(headers, "Referer: https://gofile.io/");
    headers = curl_slist_append(headers, "Accept: application/json");

    setup_common_curl(curl);
    curl_easy_setopt(curl, CURLOPT_URL, "https://api.gofile.io/accounts");
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, "");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, 0L);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &mem);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 45L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        snprintf(err_buf, err_len, "Erro de rede ao criar sessao: %s", curl_easy_strerror(res));
        free(mem.data);
        return false;
    }
    if (http_code == 429) {
        snprintf(err_buf, err_len, "Gofile rate limit (429). Aguarde ~30s e aperte X.");
        free(mem.data);
        return false;
    }
    if (http_code != 200 || !mem.data) {
        snprintf(err_buf, err_len, "Erro HTTP %ld ao criar token guest", http_code);
        free(mem.data);
        return false;
    }

    json_error_t jerr;
    json_t *root = json_loads(mem.data, 0, &jerr);
    free(mem.data);
    if (!root) {
        snprintf(err_buf, err_len, "JSON invalido do Gofile (/accounts)");
        return false;
    }

    json_t *data = json_object_get(root, "data");
    json_t *tok = data ? json_object_get(data, "token") : NULL;
    if (!json_is_string(tok)) {
        json_decref(root);
        snprintf(err_buf, err_len, "Token ausente na resposta do Gofile");
        return false;
    }

    const char *tstr = json_string_value(tok);
    strncpy(g_account_token, tstr, sizeof(g_account_token) - 1);
    g_account_token[sizeof(g_account_token) - 1] = '\0';
    save_mem_to_file(GOFILE_TOKEN_CACHE, g_account_token, strlen(g_account_token));

    json_decref(root);
    return true;
}

static bool download_wt_js(char *err_buf, size_t err_len) {
    CURL *curl = curl_easy_init();
    if (!curl) return false;

    MemBuf mem = {0};
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Referer: https://gofile.io/");

    setup_common_curl(curl);
    curl_easy_setopt(curl, CURLOPT_URL, "https://gofile.io/js/wt.obf.js");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &mem);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 45L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || http_code != 200 || !mem.data || mem.size < 100) {
        if (err_buf && err_len > 0) {
            snprintf(err_buf, err_len, "Nao foi possivel baixar wt.obf.js (HTTP %ld)", http_code);
        }
        free(mem.data);
        return false;
    }

    free(g_wt_js_code);
    g_wt_js_code = mem.data;
    g_wt_js_len = mem.size;
    save_mem_to_file(GOFILE_WT_JS_CACHE, g_wt_js_code, g_wt_js_len);
    return true;
}

static bool compute_wt_duktape(const char *token, char *out_wt, size_t out_len) {
    if (!g_wt_js_code || g_wt_js_len == 0) return false;

    duk_context *ctx = duk_create_heap_default();
    if (!ctx) return false;

    char setup_js[1024];
    int64_t offset_ms = g_has_server_time ? (g_server_time_offset * 1000LL) : 0LL;
    snprintf(setup_js, sizeof(setup_js),
             "var window = this; var self = this;"
             "var navigator = { userAgent: \"%s\", language: \"%s\", languages: [\"%s\"] };"
             "var __origDateNow = Date.now;"
             "Date.now = function() { return __origDateNow() + (%lld); };",
             GOFILE_UA, GOFILE_LANG, GOFILE_LANG, (long long)offset_ms);

    bool ok = false;
    if (duk_peval_string(ctx, setup_js) == 0) {
        duk_pop(ctx);
        if (duk_peval_lstring(ctx, g_wt_js_code, g_wt_js_len) == 0) {
            duk_pop(ctx);
            char call_js[384];
            snprintf(call_js, sizeof(call_js), "generateWT(\"%s\")", token ? token : "");
            if (duk_peval_string(ctx, call_js) == 0) {
                const char *wt = duk_get_string(ctx, -1);
                if (wt && strlen(wt) >= 16 && strlen(wt) < out_len) {
                    strncpy(out_wt, wt, out_len - 1);
                    out_wt[out_len - 1] = '\0';
                    ok = true;
                }
            }
        }
    }

    duk_destroy_heap(ctx);
    return ok;
}

static void compute_wt_fallback(const char *token, char *out_wt, size_t out_len) {
    int64_t now_s = (int64_t)time(NULL) + (g_has_server_time ? g_server_time_offset : 0);
    int64_t window = now_s / 14400;

    char raw[768];
    snprintf(raw, sizeof(raw), "%s::%s::%s::%lld::%s",
             GOFILE_UA, GOFILE_LANG, token ? token : "", (long long)window, GOFILE_FALLBACK_SALT);

    unsigned char hash[32];
    mbedtls_sha256((const unsigned char *)raw, strlen(raw), hash, 0);

    if (out_len >= 65) {
        for (int i = 0; i < 32; i++) {
            snprintf(out_wt + (i * 2), 3, "%02x", hash[i]);
        }
        out_wt[64] = '\0';
    }
}

static void compute_wt(const char *token, char *out_wt, size_t out_len) {
    if (compute_wt_duktape(token, out_wt, out_len)) {
        snprintf(g_wt_mode_label, sizeof(g_wt_mode_label), "wt.obf.js (auto)");
    } else {
        compute_wt_fallback(token, out_wt, out_len);
        snprintf(g_wt_mode_label, sizeof(g_wt_mode_label), "sha256 fallback");
    }
}

void gofile_global_init(void) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    ensure_dir_recursive(GOFILE_BASE_DIR);
    ensure_dir_recursive(GOFILE_DOWNLOAD_DIR);
}

void gofile_global_cleanup(void) {
    free(g_wt_js_code);
    g_wt_js_code = NULL;
    g_wt_js_len = 0;
    curl_global_cleanup();
}

const char *gofile_get_wt_mode_label(void) {
    return g_wt_mode_label;
}

bool gofile_ensure_session(bool force_refresh, char *err_buf, size_t err_len) {
    if (force_refresh || !g_wt_js_code) {
        if (!force_refresh) {
            load_file_to_mem(GOFILE_WT_JS_CACHE, &g_wt_js_code, &g_wt_js_len);
        }
        if (force_refresh || !g_wt_js_code) {
            download_wt_js(NULL, 0); // Best effort; fallback exists if offline/blocked
        }
    }

    if (!force_refresh && g_account_token[0] == '\0') {
        load_cached_token();
    }

    if (force_refresh || g_account_token[0] == '\0') {
        if (!fetch_new_guest_token(err_buf, err_len)) {
            return false;
        }
    }
    return true;
}

static int compare_items(const void *a, const void *b) {
    const GofileItem *ia = (const GofileItem *)a;
    const GofileItem *ib = (const GofileItem *)b;
    if (ia->is_folder != ib->is_folder) {
        return ia->is_folder ? -1 : 1;
    }
    return strcasecmp(ia->name, ib->name);
}

static bool fetch_contents_once(const char *content_id,
                                GofileListing *out_listing,
                                long *out_http_code,
                                char *err_buf,
                                size_t err_len) {
    char wt[128] = {0};
    compute_wt(g_account_token, wt, sizeof(wt));

    CURL *curl = curl_easy_init();
    if (!curl) {
        snprintf(err_buf, err_len, "Falha ao inicializar libcurl");
        return false;
    }

    char url[512];
    snprintf(url, sizeof(url), "https://api.gofile.io/contents/%s?cache=true", content_id);

    char auth_hdr[320];
    char wt_hdr[200];
    char bl_hdr[64];
    snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", g_account_token);
    snprintf(wt_hdr, sizeof(wt_hdr), "X-Website-Token: %s", wt);
    snprintf(bl_hdr, sizeof(bl_hdr), "X-BL: %s", GOFILE_LANG);

    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, auth_hdr);
    headers = curl_slist_append(headers, wt_hdr);
    headers = curl_slist_append(headers, bl_hdr);
    headers = curl_slist_append(headers, "Origin: https://gofile.io");
    headers = curl_slist_append(headers, "Referer: https://gofile.io/");
    headers = curl_slist_append(headers, "Accept: application/json");

    MemBuf mem = {0};
    setup_common_curl(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &mem);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 45L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    if (out_http_code) *out_http_code = http_code;

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        snprintf(err_buf, err_len, "Erro de rede: %s", curl_easy_strerror(res));
        free(mem.data);
        return false;
    }
    if (http_code == 429) {
        snprintf(err_buf, err_len, "Gofile rate limit (429). Aguarde ~30s e aperte X.");
        free(mem.data);
        return false;
    }
    if (http_code != 200 || !mem.data) {
        snprintf(err_buf, err_len, "Gofile retornou HTTP %ld", http_code);
        free(mem.data);
        return false;
    }

    json_error_t jerr;
    json_t *root = json_loads(mem.data, 0, &jerr);
    free(mem.data);
    if (!root) {
        snprintf(err_buf, err_len, "Erro ao ler JSON do Gofile");
        return false;
    }

    const char *status = json_string_value(json_object_get(root, "status"));
    if (!status || strcmp(status, "ok") != 0) {
        snprintf(err_buf, err_len, "API Gofile: %s", status ? status : "erro desconhecido");
        if (out_http_code && status &&
            (strstr(status, "notPremium") || strstr(status, "notAuthorized") || strstr(status, "wrongToken"))) {
            *out_http_code = 401;
        }
        json_decref(root);
        return false;
    }

    json_t *data = json_object_get(root, "data");
    if (!json_is_object(data)) {
        snprintf(err_buf, err_len, "Resposta sem campo data");
        json_decref(root);
        return false;
    }

    memset(out_listing, 0, sizeof(*out_listing));
    strncpy(out_listing->folder_id, content_id, sizeof(out_listing->folder_id) - 1);
    const char *fname = json_string_value(json_object_get(data, "name"));
    strncpy(out_listing->folder_name, fname ? fname : content_id, sizeof(out_listing->folder_name) - 1);

    json_t *children = json_object_get(data, "children");
    if (json_is_object(children)) {
        size_t total = json_object_size(children);
        if (total > 0) {
            out_listing->items = (GofileItem *)calloc(total, sizeof(GofileItem));
            if (out_listing->items) {
                const char *key;
                json_t *val;
                size_t idx = 0;
                json_object_foreach(children, key, val) {
                    if (!json_is_object(val)) continue;
                    GofileItem *it = &out_listing->items[idx];
                    const char *id = json_string_value(json_object_get(val, "id"));
                    const char *name = json_string_value(json_object_get(val, "name"));
                    const char *type = json_string_value(json_object_get(val, "type"));
                    const char *link = json_string_value(json_object_get(val, "link"));
                    json_t *jsize = json_object_get(val, "size");
                    json_t *jctime = json_object_get(val, "createTime");

                    strncpy(it->id, id ? id : key, sizeof(it->id) - 1);
                    strncpy(it->name, name ? name : key, sizeof(it->name) - 1);
                    if (link) strncpy(it->link, link, sizeof(it->link) - 1);
                    it->is_folder = (type && strcmp(type, "folder") == 0);
                    if (json_is_integer(jsize)) {
                        it->size = (uint64_t)json_integer_value(jsize);
                    }
                    if (json_is_integer(jctime)) {
                        it->create_time = (int64_t)json_integer_value(jctime);
                    }
                    idx++;
                }
                out_listing->count = idx;
                if (idx > 1) {
                    qsort(out_listing->items, idx, sizeof(GofileItem), compare_items);
                }
            }
        }
    }

    json_decref(root);
    return true;
}

    // Cache de pastas em RAM (evita bater no Gofile repetidamente e evita 429!)
typedef struct {
    char content_id[GOFILE_MAX_ID];
    GofileListing listing;
    bool used;
} FolderCacheSlot;

#define FOLDER_CACHE_MAX 32
static FolderCacheSlot g_folder_cache[FOLDER_CACHE_MAX];

static void clone_listing(const GofileListing *src, GofileListing *dst) {
    memset(dst, 0, sizeof(*dst));
    strncpy(dst->folder_id, src->folder_id, sizeof(dst->folder_id) - 1);
    strncpy(dst->folder_name, src->folder_name, sizeof(dst->folder_name) - 1);
    dst->count = src->count;
    if (src->count > 0 && src->items) {
        dst->items = (GofileItem *)malloc(src->count * sizeof(GofileItem));
        if (dst->items) {
            memcpy(dst->items, src->items, src->count * sizeof(GofileItem));
        } else {
            dst->count = 0;
        }
    }
}

static bool folder_cache_get(const char *content_id, GofileListing *out) {
    for (int i = 0; i < FOLDER_CACHE_MAX; i++) {
        if (g_folder_cache[i].used && strcmp(g_folder_cache[i].content_id, content_id) == 0) {
            clone_listing(&g_folder_cache[i].listing, out);
            return true;
        }
    }
    return false;
}

static void folder_cache_put(const char *content_id, const GofileListing *src) {
    int slot = -1;
    for (int i = 0; i < FOLDER_CACHE_MAX; i++) {
        if (g_folder_cache[i].used && strcmp(g_folder_cache[i].content_id, content_id) == 0) {
            slot = i;
            break;
        }
        if (!g_folder_cache[i].used && slot < 0) slot = i;
    }
    if (slot < 0) slot = 0;
    gofile_free_listing(&g_folder_cache[slot].listing);
    strncpy(g_folder_cache[slot].content_id, content_id, sizeof(g_folder_cache[slot].content_id) - 1);
    g_folder_cache[slot].content_id[sizeof(g_folder_cache[slot].content_id) - 1] = '\0';
    clone_listing(src, &g_folder_cache[slot].listing);
    g_folder_cache[slot].used = true;
}

bool gofile_list_folder(const char *content_id, GofileListing *out_listing, char *err_buf, size_t err_len) {
    if (folder_cache_get(content_id, out_listing)) {
        return true;
    }

    if (!gofile_ensure_session(false, err_buf, err_len)) {
        return false;
    }

    long http_code = 0;
    if (fetch_contents_once(content_id, out_listing, &http_code, err_buf, err_len)) {
        folder_cache_put(content_id, out_listing);
        return true;
    }

    // Rate limit (429): troca o token guest antigo por um novo + espera curta e tenta de novo!
    if (http_code == 429) {
        for (int attempt = 0; attempt < 2; attempt++) {
            usleep(attempt == 0 ? 1500000 : 3000000);
            unlink(GOFILE_TOKEN_CACHE);
            g_account_token[0] = '\0';
            if (fetch_new_guest_token(err_buf, err_len)) {
                http_code = 0;
                if (fetch_contents_once(content_id, out_listing, &http_code, err_buf, err_len)) {
                    folder_cache_put(content_id, out_listing);
                    return true;
                }
                if (http_code != 429) break;
            }
        }
    }

    // If unauthorized (401 / wt changed / expired token), refresh wt.obf.js first and retry
    if (http_code == 401 || http_code == 403) {
        download_wt_js(NULL, 0);
        http_code = 0;
        if (fetch_contents_once(content_id, out_listing, &http_code, err_buf, err_len)) {
            folder_cache_put(content_id, out_listing);
            return true;
        }
        // Still unauthorized? Refresh guest account token too and retry once more
        if (http_code == 401 || http_code == 403) {
            if (fetch_new_guest_token(err_buf, err_len)) {
                if (fetch_contents_once(content_id, out_listing, &http_code, err_buf, err_len)) {
                    folder_cache_put(content_id, out_listing);
                    return true;
                }
            }
        }
    }

    return false;
}

void gofile_free_listing(GofileListing *listing) {
    if (!listing) return;
    free(listing->items);
    listing->items = NULL;
    listing->count = 0;
}

static void folder_cache_clear(void) {
    for (int i = 0; i < FOLDER_CACHE_MAX; i++) {
        if (g_folder_cache[i].used) {
            gofile_free_listing(&g_folder_cache[i].listing);
            g_folder_cache[i].used = false;
        }
    }
}

static bool parse_catalog_json_root(json_t *root, GofileListing *out_listing, bool check_age) {
    if (!root || !json_is_object(root)) return false;

    if (check_age) {
        json_t *jts = json_object_get(root, "cached_at");
        int64_t cached_at = (jts && json_is_integer(jts)) ? (int64_t)json_integer_value(jts) : 0;
        int64_t now_s = (int64_t)time(NULL);
        if (cached_at > 0 && now_s > cached_at && (now_s - cached_at) > 7200) {
            return false;
        }
    }

    // Optional guest token from CDN catalog so direct storeX downloads work even if api.gofile.io is rate-limited
    const char *gtok = json_string_value(json_object_get(root, "guest_token"));
    if (gtok && strlen(gtok) >= 8 && strlen(gtok) < sizeof(g_account_token)) {
        snprintf(g_account_token, sizeof(g_account_token), "%s", gtok);
        save_mem_to_file(GOFILE_TOKEN_CACHE, g_account_token, strlen(g_account_token));
    }

    json_t *jitems = json_object_get(root, "items");
    if (!jitems || !json_is_array(jitems) || json_array_size(jitems) == 0) {
        return false;
    }

    memset(out_listing, 0, sizeof(*out_listing));
    const char *fid = json_string_value(json_object_get(root, "folder_id"));
    const char *fname = json_string_value(json_object_get(root, "folder_name"));
    snprintf(out_listing->folder_id, sizeof(out_listing->folder_id), "%s", fid ? fid : GOFILE_ROOT_CONTENT_ID);
    snprintf(out_listing->folder_name, sizeof(out_listing->folder_name), "%s", fname ? fname : "Port");

    size_t n = json_array_size(jitems);
    out_listing->items = (GofileItem *)calloc(n, sizeof(GofileItem));
    if (!out_listing->items) return false;

    size_t idx = 0;
    size_t i = 0;
    json_t *v = NULL;
    json_array_foreach(jitems, i, v) {
        if (!json_is_object(v)) continue;
        GofileItem *it = &out_listing->items[idx];
        const char *id = json_string_value(json_object_get(v, "id"));
        const char *name = json_string_value(json_object_get(v, "name"));
        const char *link = json_string_value(json_object_get(v, "link"));
        const char *flbl = json_string_value(json_object_get(v, "folder_label"));
        json_t *jsz = json_object_get(v, "size");
        json_t *jct = json_object_get(v, "create_time");

        if (id) snprintf(it->id, sizeof(it->id), "%s", id);
        if (name) snprintf(it->name, sizeof(it->name), "%s", name);
        if (link) snprintf(it->link, sizeof(it->link), "%s", link);
        if (flbl) snprintf(it->folder_label, sizeof(it->folder_label), "%s", flbl);
        it->size = (jsz && json_is_integer(jsz)) ? (uint64_t)json_integer_value(jsz) : 0;
        it->create_time = (jct && json_is_integer(jct)) ? (int64_t)json_integer_value(jct) : 0;
        it->is_folder = false;
        idx++;
    }
    out_listing->count = idx;
    return idx > 0;
}

static bool catalog_cache_load(GofileListing *out_listing, bool ignore_age) {
    json_error_t jerr;
    json_t *root = json_load_file(GOFILE_CATALOG_CACHE, 0, &jerr);
    if (!root) return false;
    bool ok = parse_catalog_json_root(root, out_listing, !ignore_age);
    json_decref(root);
    return ok;
}

static bool fetch_cdn_catalog(GofileListing *out_listing, char *err_buf, size_t err_len) {
    CURL *curl = curl_easy_init();
    if (!curl) return false;

    MemBuf mem = {0};
    setup_common_curl(curl);
    curl_easy_setopt(curl, CURLOPT_URL, GOFILE_CDN_CATALOG_URL);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_mem_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &mem);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || http_code != 200 || !mem.data || mem.size < 20) {
        if (err_buf && err_len > 0) {
            snprintf(err_buf, err_len, "CDN HTTP %ld (%s)", http_code, curl_easy_strerror(res));
        }
        free(mem.data);
        return false;
    }

    json_error_t jerr;
    json_t *root = json_loads(mem.data, 0, &jerr);
    bool ok = parse_catalog_json_root(root, out_listing, false);
    if (ok) {
        save_mem_to_file(GOFILE_CATALOG_CACHE, mem.data, mem.size);
        snprintf(g_wt_mode_label, sizeof(g_wt_mode_label), "GitHub CDN");
    }
    if (root) json_decref(root);
    free(mem.data);
    return ok;
}

static void catalog_cache_save(const GofileListing *listing) {
    if (!listing || listing->count == 0) return;
    ensure_dir_recursive(GOFILE_BASE_DIR);

    json_t *root = json_object();
    json_object_set_new(root, "cached_at", json_integer((json_int_t)time(NULL)));
    json_object_set_new(root, "folder_id", json_string(listing->folder_id));
    json_object_set_new(root, "folder_name", json_string(listing->folder_name));

    json_t *arr = json_array();
    for (size_t i = 0; i < listing->count; i++) {
        const GofileItem *it = &listing->items[i];
        json_t *o = json_object();
        json_object_set_new(o, "id", json_string(it->id));
        json_object_set_new(o, "name", json_string(it->name));
        json_object_set_new(o, "link", json_string(it->link));
        json_object_set_new(o, "folder_label", json_string(it->folder_label));
        json_object_set_new(o, "size", json_integer((json_int_t)it->size));
        json_object_set_new(o, "create_time", json_integer((json_int_t)it->create_time));
        json_array_append_new(arr, o);
    }
    json_object_set_new(root, "items", arr);
    json_dump_file(root, GOFILE_CATALOG_CACHE, JSON_COMPACT);
    json_decref(root);
}

static void append_item(GofileItem **arr, size_t *count, size_t *cap, const GofileItem *it) {
    if (*count >= *cap) {
        size_t next_cap = (*cap == 0) ? 64 : (*cap * 2);
        GofileItem *n = (GofileItem *)realloc(*arr, next_cap * sizeof(GofileItem));
        if (!n) return;
        *arr = n;
        *cap = next_cap;
    }
    (*arr)[(*count)++] = *it;
}

static bool catalog_romfs_load(GofileListing *out_listing) {
    json_error_t jerr;
    json_t *root = json_load_file("romfs:/catalog.json", 0, &jerr);
    if (!root) return false;
    bool ok = parse_catalog_json_root(root, out_listing, false);
    if (ok) {
        snprintf(g_wt_mode_label, sizeof(g_wt_mode_label), "Catalogo Embutido");
    }
    json_decref(root);
    return ok;
}

bool gofile_load_flat_catalog(const char *root_id,
                              bool force_refresh,
                              GofileListing *out_listing,
                              GofileScanProgressCb scan_cb,
                              void *userdata,
                              char *err_buf,
                              size_t err_len) {
    // 1. Primary universal source: GitHub CDN catalog.json (instant, auto-synced every 2h when repo is public)
    char cdn_err[128] = {0};
    if (fetch_cdn_catalog(out_listing, cdn_err, sizeof(cdn_err))) {
        return true;
    }

    // 2. If local SD cache exists and is fresh (< 2 hours) and user didn't press [X], load instantly!
    if (!force_refresh && catalog_cache_load(out_listing, false)) {
        return true;
    }

    // 3. Auto-scan Gofile + all subfolders (runs automatically when SD cache is missing or > 2 hours old, or on [X])
    if (force_refresh) {
        folder_cache_clear();
    }

    GofileListing root_list = {0};
    if (!gofile_list_folder(root_id, &root_list, err_buf, err_len)) {
        // Never leave the user with an empty screen! Fallback to stale SD cache or embedded romfs catalog
        if (catalog_cache_load(out_listing, true)) return true;
        if (catalog_romfs_load(out_listing)) return true;
        return false;
    }

    GofileItem *flat = NULL;
    size_t flat_cnt = 0;
    size_t flat_cap = 0;

    // Count subfolders first for progress reporting
    int total_subs = 0;
    for (size_t i = 0; i < root_list.count; i++) {
        if (root_list.items[i].is_folder) total_subs++;
    }

    int cur_sub = 0;
    for (size_t i = 0; i < root_list.count; i++) {
        GofileItem it = root_list.items[i];
        if (!it.is_folder) {
            it.folder_label[0] = '\0';
            append_item(&flat, &flat_cnt, &flat_cap, &it);
        } else {
            cur_sub++;
            if (scan_cb) scan_cb(cur_sub, total_subs, it.name, userdata);
            usleep(1500000); // 1.5s gentle pacing to avoid Gofile 429 rate limit

            GofileListing sub = {0};
            char sub_err[128] = {0};
            if (gofile_list_folder(it.id, &sub, sub_err, sizeof(sub_err))) {
                for (size_t j = 0; j < sub.count; j++) {
                    GofileItem sit = sub.items[j];
                    if (!sit.is_folder) {
                        snprintf(sit.folder_label, sizeof(sit.folder_label), "%s", it.name);
                        append_item(&flat, &flat_cnt, &flat_cap, &sit);
                    } else {
                        // One extra level deep if nested folder exists
                        usleep(350000);
                        GofileListing sub2 = {0};
                        if (gofile_list_folder(sit.id, &sub2, sub_err, sizeof(sub_err))) {
                            for (size_t k = 0; k < sub2.count; k++) {
                                if (!sub2.items[k].is_folder) {
                                    GofileItem s2 = sub2.items[k];
                                    snprintf(s2.folder_label, sizeof(s2.folder_label), "%s / %s", it.name, sit.name);
                                    append_item(&flat, &flat_cnt, &flat_cap, &s2);
                                }
                            }
                            gofile_free_listing(&sub2);
                        }
                    }
                }
                gofile_free_listing(&sub);
            }
        }
    }

    memset(out_listing, 0, sizeof(*out_listing));
    snprintf(out_listing->folder_id, sizeof(out_listing->folder_id), "%s", root_list.folder_id);
    snprintf(out_listing->folder_name, sizeof(out_listing->folder_name), "%s", root_list.folder_name);
    out_listing->items = flat;
    out_listing->count = flat_cnt;
    gofile_free_listing(&root_list);

    catalog_cache_save(out_listing);
    return true;
}

#define FAT32_SAFE_LIMIT  4290000000ULL
#define SPLIT_PART_BYTES  0x80000000ULL // 2 GiB por parte (seguro no FAT32!)

typedef struct {
    FILE *fp;
    char *io_buf;
    size_t io_buf_sz;
    bool is_split;
    char split_dir[512];
    int part_idx;
    uint64_t part_written;
    uint64_t resume_offset;
    uint64_t expected_total;
    GofileProgressCb cb;
    void *userdata;
    bool cancelled;
    bool write_error;
    CURL *curl;
} DownloadCtx;

static bool open_split_part(DownloadCtx *ctx, int idx, const char *mode) {
    if (ctx->fp) {
        fflush(ctx->fp);
        fclose(ctx->fp);
        ctx->fp = NULL;
    }
    char ppath[560];
    snprintf(ppath, sizeof(ppath), "%s/%02d", ctx->split_dir, idx);
    ctx->fp = fopen(ppath, mode);
    if (!ctx->fp) return false;
    if (ctx->io_buf) setvbuf(ctx->fp, ctx->io_buf, _IOFBF, ctx->io_buf_sz);
    ctx->part_idx = idx;
    return true;
}

static size_t dl_write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    DownloadCtx *ctx = (DownloadCtx *)userdata;
    size_t total = size * nmemb;
    if (!ctx->is_split) {
        return fwrite(ptr, 1, total, ctx->fp);
    }

    const uint8_t *p = (const uint8_t *)ptr;
    size_t rem = total;
    while (rem > 0) {
        if (ctx->part_written >= SPLIT_PART_BYTES) {
            if (!open_split_part(ctx, ctx->part_idx + 1, "wb")) {
                ctx->write_error = true;
                return 0;
            }
            ctx->part_written = 0;
        }
        uint64_t room = SPLIT_PART_BYTES - ctx->part_written;
        size_t chunk = (rem < room) ? rem : (size_t)room;
        if (fwrite(p, 1, chunk, ctx->fp) != chunk) {
            ctx->write_error = true;
            return 0;
        }
        ctx->part_written += chunk;
        p += chunk;
        rem -= chunk;
    }
    return total;
}

static int dl_xferinfo_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                          curl_off_t ultotal, curl_off_t ulnow) {
    (void)ultotal;
    (void)ulnow;
    DownloadCtx *ctx = (DownloadCtx *)clientp;
    if (!ctx->cb) return 0;

    uint64_t total = (dltotal > 0) ? (ctx->resume_offset + (uint64_t)dltotal) : ctx->expected_total;
    uint64_t now = ctx->resume_offset + (uint64_t)dlnow;

    double speed = 0.0;
    curl_off_t sp = 0;
    if (curl_easy_getinfo(ctx->curl, CURLINFO_SPEED_DOWNLOAD_T, &sp) == CURLE_OK) {
        speed = (double)sp;
    }

    if (!ctx->cb(now, total, speed, ctx->userdata)) {
        ctx->cancelled = true;
        return 1; // Abort transfer
    }
    return 0;
}

bool gofile_download_file(const GofileItem *item,
                          const char *dest_path,
                          GofileProgressCb progress_cb,
                          void *userdata,
                          bool *cancelled,
                          char *err_buf,
                          size_t err_len) {
    if (cancelled) *cancelled = false;
    if (!item || item->link[0] == '\0') {
        snprintf(err_buf, err_len, "Item sem link direto de download");
        return false;
    }

    bool is_split = (item->size >= FAT32_SAFE_LIMIT);
    char part_path[512];
    char split_dir[512];
    snprintf(part_path, sizeof(part_path), "%s.part", dest_path);
    snprintf(split_dir, sizeof(split_dir), "%s", dest_path);

    uint64_t resume_from = 0;
    int start_part = 0;
    uint64_t start_part_written = 0;

    size_t io_buf_sz = 4 * 1024 * 1024;
    char *io_buf = (char *)malloc(io_buf_sz);
    if (!io_buf) {
        io_buf_sz = 2 * 1024 * 1024;
        io_buf = (char *)malloc(io_buf_sz);
    }
    FILE *fp = NULL;

    if (is_split) {
        ensure_dir_recursive(split_dir);
        // Calcula quantas partes ja foram baixadas para retomar exatamente de onde parou!
        for (int idx = 0; idx < 64; idx++) {
            char ppath[560];
            snprintf(ppath, sizeof(ppath), "%s/%02d", split_dir, idx);
            struct stat st;
            if (stat(ppath, &st) != 0) break;
            if ((uint64_t)st.st_size == SPLIT_PART_BYTES) {
                resume_from += SPLIT_PART_BYTES;
                start_part = idx + 1;
                start_part_written = 0;
            } else {
                resume_from += (uint64_t)st.st_size;
                start_part = idx;
                start_part_written = (uint64_t)st.st_size;
                break;
            }
        }
        if (item->size > 0 && resume_from >= item->size) {
            free(io_buf);
            return true; // Ja baixado completo!
        }
        char ppath[560];
        snprintf(ppath, sizeof(ppath), "%s/%02d", split_dir, start_part);
        fp = fopen(ppath, start_part_written > 0 ? "ab" : "wb");
        if (!fp) {
            free(io_buf);
            snprintf(err_buf, err_len, "Nao foi possivel abrir parte %02d no SD: %s", start_part, strerror(errno));
            return false;
        }
        if (io_buf) setvbuf(fp, io_buf, _IOFBF, io_buf_sz);
    } else {
        struct stat st;
        if (stat(part_path, &st) == 0 && st.st_size > 0) {
            if (item->size == 0 || (uint64_t)st.st_size < item->size) {
                resume_from = (uint64_t)st.st_size;
            } else {
                unlink(part_path);
            }
        }
        fp = fopen(part_path, resume_from > 0 ? "ab" : "wb");
        if (!fp) {
            free(io_buf);
            snprintf(err_buf, err_len, "Nao foi possivel abrir arquivo no SD: %s", strerror(errno));
            return false;
        }
        if (io_buf) setvbuf(fp, io_buf, _IOFBF, io_buf_sz);
    }

    CURL *curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        free(io_buf);
        snprintf(err_buf, err_len, "Falha ao inicializar libcurl");
        return false;
    }

    DownloadCtx dctx = {
        .fp = fp,
        .io_buf = io_buf,
        .io_buf_sz = io_buf_sz,
        .is_split = is_split,
        .split_dir = {0},
        .part_idx = start_part,
        .part_written = start_part_written,
        .resume_offset = resume_from,
        .expected_total = item->size,
        .cb = progress_cb,
        .userdata = userdata,
        .cancelled = false,
        .write_error = false,
        .curl = curl,
    };
    strncpy(dctx.split_dir, split_dir, sizeof(dctx.split_dir) - 1);

    char cookie_hdr[320];
    snprintf(cookie_hdr, sizeof(cookie_hdr), "accountToken=%s", g_account_token);

    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Referer: https://gofile.io/");

    setup_common_curl(curl);
    curl_easy_setopt(curl, CURLOPT_URL, item->link);
    curl_easy_setopt(curl, CURLOPT_COOKIE, cookie_hdr);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, dl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &dctx);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, dl_xferinfo_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &dctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 512 * 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 120L);
    if (resume_from > 0) {
        curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)resume_from);
    }

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (dctx.fp) {
        fflush(dctx.fp);
        fclose(dctx.fp);
    }
    free(io_buf);

    if (dctx.cancelled) {
        if (cancelled) *cancelled = true;
        snprintf(err_buf, err_len, "Download cancelado (progresso salvo para retomar)");
        return false;
    }

    // If server ignored Range and returned 200 on a resume attempt, restart clean (single-file)
    if (!is_split && res == CURLE_OK && resume_from > 0 && http_code == 200) {
        unlink(part_path);
        return gofile_download_file(item, dest_path, progress_cb, userdata, cancelled, err_buf, err_len);
    }

    // If guest token expired (401/403), fetch a fresh guest token once and retry automatically
    static bool s_retrying_dl_auth = false;
    if (!s_retrying_dl_auth && (http_code == 401 || http_code == 403)) {
        if (fetch_new_guest_token(err_buf, err_len)) {
            s_retrying_dl_auth = true;
            bool ok_retry = gofile_download_file(item, dest_path, progress_cb, userdata, cancelled, err_buf, err_len);
            s_retrying_dl_auth = false;
            return ok_retry;
        }
    }

    if (dctx.write_error || res != CURLE_OK || (http_code != 200 && http_code != 206)) {
        snprintf(err_buf, err_len, "Falha no download (HTTP %ld / %s)", http_code, curl_easy_strerror(res));
        return false;
    }

    if (!is_split) {
        unlink(dest_path);
        if (rename(part_path, dest_path) != 0) {
            snprintf(err_buf, err_len, "Erro ao renomear arquivo baixado: %s", strerror(errno));
            return false;
        }
    }

    return true;
}

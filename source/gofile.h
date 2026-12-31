#ifndef GOFILE_H
#define GOFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GOFILE_ROOT_CONTENT_ID "u743J0"
#define GOFILE_BASE_DIR        "sdmc:/switch/SwitchNaMaoPorts"
#define GOFILE_DOWNLOAD_DIR    "sdmc:/switch/SwitchNaMaoPorts/downloads"
#define GOFILE_TOKEN_CACHE     "sdmc:/switch/SwitchNaMaoPorts/token.cache"
#define GOFILE_WT_JS_CACHE     "sdmc:/switch/SwitchNaMaoPorts/wt.obf.js"

#define GOFILE_MAX_NAME 256
#define GOFILE_MAX_URL  1024
#define GOFILE_MAX_ID   128

typedef struct {
    char id[GOFILE_MAX_ID];
    char name[GOFILE_MAX_NAME];
    char link[GOFILE_MAX_URL];
    uint64_t size;
    int64_t create_time;
    bool is_folder;
} GofileItem;

typedef struct {
    char folder_id[GOFILE_MAX_ID];
    char folder_name[GOFILE_MAX_NAME];
    GofileItem *items;
    size_t count;
} GofileListing;

typedef bool (*GofileProgressCb)(uint64_t downloaded, uint64_t total, double speed_bps, void *userdata);

void gofile_global_init(void);
void gofile_global_cleanup(void);

// Ensures a valid guest token (cached on SD) and wt.obf.js (cached on SD).
bool gofile_ensure_session(bool force_refresh, char *err_buf, size_t err_len);

// Fetches folder contents for content_id (e.g. "u743J0" or subfolder UUID).
bool gofile_list_folder(const char *content_id, GofileListing *out_listing, char *err_buf, size_t err_len);
void gofile_free_listing(GofileListing *listing);

// Downloads a file with resume support (.part) and progress callback.
// Returns true on success, false on error or cancel (sets *cancelled = true if cancelled by cb).
bool gofile_download_file(const GofileItem *item,
                          const char *dest_path,
                          GofileProgressCb progress_cb,
                          void *userdata,
                          bool *cancelled,
                          char *err_buf,
                          size_t err_len);

const char *gofile_get_wt_mode_label(void);

#ifdef __cplusplus
}
#endif

#endif // GOFILE_H

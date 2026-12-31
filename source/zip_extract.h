#ifndef ZIP_EXTRACT_H
#define ZIP_EXTRACT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    EXTRACT_MODE_AUTO = 0,       // Smart detection: root SD if switch/atmosphere present, else /switch/
    EXTRACT_MODE_SWITCH_DIR = 1, // Always extract into sdmc:/switch/ (or sdmc:/switch/<zipname>/)
    EXTRACT_MODE_SD_ROOT = 2     // Always extract into sdmc:/
} ExtractMode;

typedef void (*ZipProgressCb)(uint32_t current_file, uint32_t total_files, const char *filename, void *userdata);

// Ensures directory and all parent directories exist.
bool ensure_dir_recursive(const char *dir_path);

// Checks if filename ends with ext (case-insensitive, e.g. ".zip", ".nro").
bool has_extension_ci(const char *filename, const char *ext);

// Extracts a ZIP file intelligently for Nintendo Switch ports.
// out_target_dir receives the directory where files were extracted.
bool extract_switch_zip(const char *zip_path,
                        const char *original_name,
                        ExtractMode mode,
                        ZipProgressCb progress_cb,
                        void *userdata,
                        char *out_target_dir,
                        size_t out_target_dir_len,
                        char *err_buf,
                        size_t err_len);

#endif // ZIP_EXTRACT_H

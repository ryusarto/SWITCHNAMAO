#ifndef ZIP_EXTRACT_H
#define ZIP_EXTRACT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EXTRACT_MODE_AUTO = 0,       // Smart detection with wrapper strip (OQB-updater style)
    EXTRACT_MODE_SWITCH_DIR = 1, // Force into sdmc:/switch/ (or sdmc:/switch/<zipname>/)
    EXTRACT_MODE_SD_ROOT = 2     // Force into sdmc:/
} ExtractMode;

typedef struct {
    char target_dir[384];
    char stripped_wrapper[256];
    char extracted_nro[512];     // Main .nro found (prefers /switch/...)
    char extracted_nsp[512];     // Main .nsp found (e.g. forwarder/port NSP inside ZIP)
    uint32_t files_extracted;
    uint32_t skipped_configs;    // Existing .ini/.sav/.toml/.cfg/.json preserved
    uint64_t total_uncompressed;
} ZipExtractResult;

typedef bool (*ZipProgressCb)(uint32_t current_file, uint32_t total_files, const char *filename, void *userdata);
typedef void (*ZipFileRecordedCb)(const char *full_path, void *userdata);

bool ensure_dir_recursive(const char *dir_path);
bool has_extension_ci(const char *filename, const char *ext);
bool is_protected_config_file(const char *filename);

bool extract_switch_zip(const char *zip_path,
                        const char *original_name,
                        ExtractMode mode,
                        bool protect_configs,
                        ZipProgressCb progress_cb,
                        ZipFileRecordedCb recorded_cb,
                        void *userdata,
                        ZipExtractResult *out_result,
                        char *err_buf,
                        size_t err_len);

#ifdef __cplusplus
}
#endif

#endif // ZIP_EXTRACT_H

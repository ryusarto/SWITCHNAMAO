#pragma once

#include "zip_extract.h"

#ifdef __cplusplus
extern "C" {
#endif

// Extracts a .rar (RAR3/RAR4/RAR5) file using the exact same smart layout detection,
// wrapper stripping, and .nro/.nsp tracking as extract_switch_zip.
bool extract_switch_rar(const char *rar_path,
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

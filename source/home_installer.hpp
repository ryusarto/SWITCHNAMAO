#pragma once

#include <cstdint>
#include <functional>
#include <string>

using HomeInstallProgressFn = std::function<void(int step, int total, const std::string& label)>;

// Creates and installs a Home Menu forwarder for an extracted .nro (using OQB-updater / Sphaira engine).
bool installNroForwarderToHome(const std::string& nro_path,
                               HomeInstallProgressFn progress,
                               std::string& installed_name_out,
                               uint64_t& installed_tid_out,
                               std::string& error_out);

// Installs a .nsp (PFS0) directly to SD Card + Home Menu via NCM + ES + NS.
bool installNspToHome(const std::string& nsp_path,
                      HomeInstallProgressFn progress,
                      uint64_t& installed_tid_out,
                      std::string& error_out);

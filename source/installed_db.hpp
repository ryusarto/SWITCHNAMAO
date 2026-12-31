#pragma once

#include <cstdint>
#include <string>
#include <vector>

enum class InstallMatchState {
    NOT_INSTALLED = 0,
    INSTALLED_UP_TO_DATE = 1,
    UPDATE_AVAILABLE = 2
};

struct InstalledPortRecord {
    std::string gofile_id;
    std::string name;
    uint64_t size = 0;
    int64_t create_time = 0;
    uint64_t title_id = 0; // Home Menu TID (0x05... forwarder or installed NSP TID)
    std::vector<std::string> files; // All extracted file paths on SD for clean full uninstall
};

class InstalledDb {
public:
    bool load(const std::string& json_path);
    bool save(const std::string& json_path) const;

    InstallMatchState matchItem(const std::string& gofile_id,
                                const std::string& name,
                                uint64_t size,
                                int64_t create_time) const;

    void upsert(const InstalledPortRecord& rec);
    bool uninstallByIndex(size_t index, const std::string& json_path, std::string& report_out);

    const std::vector<InstalledPortRecord>& records() const { return records_; }

private:
    std::vector<InstalledPortRecord> records_;
};

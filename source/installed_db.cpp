#include "installed_db.hpp"

#include <jansson.h>
#include <switch.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <set>
#include <strings.h>
#include <unistd.h>

namespace {

std::string normalizePortKey(const std::string& name) {
    std::string s = name;
    // Strip extension
    auto dot = s.find_last_of('.');
    if (dot != std::string::npos && dot > 0) s.resize(dot);
    // Lowercase alphanumeric only for fuzzy match across version bumps
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool isProtectedRootDir(const std::string& dir) {
    static const char* kProtected[] = {
        "sdmc:", "sdmc:/", "sdmc:/switch", "sdmc:/atmosphere",
        "sdmc:/atmosphere/contents", "sdmc:/retroarch", "sdmc:/retroarch/cores",
        "sdmc:/config", "sdmc:/roms", "sdmc:/bootloader", "sdmc:/themes",
        "sdmc:/games", "sdmc:/SaltySD", "sdmc:/Nintendo", "sdmc:/emuMMC"
    };
    for (const char* p : kProtected) {
        if (strcasecmp(dir.c_str(), p) == 0) return true;
    }
    return false;
}

} // namespace

bool InstalledDb::load(const std::string& json_path) {
    records_.clear();
    json_error_t jerr;
    json_t* root = json_load_file(json_path.c_str(), 0, &jerr);
    if (!root || !json_is_array(root)) {
        if (root) json_decref(root);
        return false;
    }

    size_t idx = 0;
    json_t* val = nullptr;
    json_array_foreach(root, idx, val) {
        if (!json_is_object(val)) continue;
        InstalledPortRecord rec;
        auto getS = [&](const char* k) -> std::string {
            json_t* v = json_object_get(val, k);
            return (v && json_is_string(v)) ? json_string_value(v) : "";
        };
        auto getI = [&](const char* k) -> int64_t {
            json_t* v = json_object_get(val, k);
            return (v && json_is_integer(v)) ? static_cast<int64_t>(json_integer_value(v)) : 0;
        };

        rec.gofile_id = getS("gofile_id");
        rec.name = getS("name");
        rec.size = static_cast<uint64_t>(getI("size"));
        rec.create_time = getI("create_time");
        std::string tid_hex = getS("title_id");
        if (!tid_hex.empty()) {
            rec.title_id = strtoull(tid_hex.c_str(), nullptr, 16);
        }

        json_t* jfiles = json_object_get(val, "files");
        if (jfiles && json_is_array(jfiles)) {
            size_t fi = 0;
            json_t* fv = nullptr;
            json_array_foreach(jfiles, fi, fv) {
                if (json_is_string(fv)) rec.files.emplace_back(json_string_value(fv));
            }
        }

        if (!rec.name.empty()) records_.push_back(std::move(rec));
    }

    json_decref(root);
    return true;
}

bool InstalledDb::save(const std::string& json_path) const {
    json_t* root = json_array();
    for (const auto& rec : records_) {
        json_t* obj = json_object();
        json_object_set_new(obj, "gofile_id", json_string(rec.gofile_id.c_str()));
        json_object_set_new(obj, "name", json_string(rec.name.c_str()));
        json_object_set_new(obj, "size", json_integer(static_cast<json_int_t>(rec.size)));
        json_object_set_new(obj, "create_time", json_integer(static_cast<json_int_t>(rec.create_time)));

        char tid_buf[24];
        snprintf(tid_buf, sizeof(tid_buf), "%016llX", static_cast<unsigned long long>(rec.title_id));
        json_object_set_new(obj, "title_id", json_string(tid_buf));

        json_t* jfiles = json_array();
        for (const auto& f : rec.files) {
            json_array_append_new(jfiles, json_string(f.c_str()));
        }
        json_object_set_new(obj, "files", jfiles);
        json_array_append_new(root, obj);
    }

    int rc = json_dump_file(root, json_path.c_str(), JSON_INDENT(2));
    json_decref(root);
    return rc == 0;
}

InstallMatchState InstalledDb::matchItem(const std::string& gofile_id,
                                         const std::string& name,
                                         uint64_t size,
                                         int64_t create_time) const {
    std::string key = normalizePortKey(name);
    for (const auto& rec : records_) {
        bool same_id = (!gofile_id.empty() && rec.gofile_id == gofile_id);
        bool same_name = (strcasecmp(rec.name.c_str(), name.c_str()) == 0);
        bool same_key = (!key.empty() && normalizePortKey(rec.name) == key);

        if (same_id || same_name || same_key) {
            // Check if newer version was uploaded (newer timestamp or different size)
            if ((create_time > 0 && rec.create_time > 0 && create_time > rec.create_time) ||
                (size > 0 && rec.size > 0 && size != rec.size)) {
                return InstallMatchState::UPDATE_AVAILABLE;
            }
            return InstallMatchState::INSTALLED_UP_TO_DATE;
        }
    }
    return InstallMatchState::NOT_INSTALLED;
}

void InstalledDb::upsert(const InstalledPortRecord& rec) {
    std::string key = normalizePortKey(rec.name);
    for (auto& existing : records_) {
        if ((!rec.gofile_id.empty() && existing.gofile_id == rec.gofile_id) ||
            strcasecmp(existing.name.c_str(), rec.name.c_str()) == 0 ||
            (!key.empty() && normalizePortKey(existing.name) == key)) {
            existing = rec;
            return;
        }
    }
    records_.push_back(rec);
}

bool InstalledDb::uninstallByIndex(size_t index, const std::string& json_path, std::string& report_out) {
    if (index >= records_.size()) return false;
    const auto rec = records_[index];

    bool removed_home = false;
    if (rec.title_id != 0) {
        if (R_SUCCEEDED(nsInitialize())) {
            if (R_SUCCEEDED(nsDeleteApplicationCompletely(rec.title_id))) {
                removed_home = true;
            }
            nsExit();
        }
    }

    int files_removed = 0;
    std::set<std::string> parent_dirs;
    for (const auto& f : rec.files) {
        if (unlink(f.c_str()) == 0) {
            files_removed++;
        }
        auto slash = f.find_last_of('/');
        while (slash != std::string::npos && slash > 6) {
            std::string dir = f.substr(0, slash);
            if (isProtectedRootDir(dir)) break;
            parent_dirs.insert(dir);
            slash = dir.find_last_of('/');
        }
    }

    // Try removing now-empty subdirectories (deepest first)
    std::vector<std::string> sorted_dirs(parent_dirs.begin(), parent_dirs.end());
    std::sort(sorted_dirs.begin(), sorted_dirs.end(),
              [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    for (const auto& d : sorted_dirs) {
        if (!isProtectedRootDir(d)) {
            rmdir(d.c_str()); // only succeeds if empty -> 100% safe!
        }
    }

    records_.erase(records_.begin() + static_cast<ptrdiff_t>(index));
    save(json_path);

    char buf[256];
    snprintf(buf, sizeof(buf), "Removido '%s' (%d arq. do SD%s)",
             rec.name.c_str(), files_removed, removed_home ? " + ícone da Home" : "");
    report_out = buf;
    return true;
}

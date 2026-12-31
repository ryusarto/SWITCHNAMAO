#include "self_update.hpp"

#include <curl/curl.h>
#include <jansson.h>

#include <cstdio>
#include <cstring>
#include <strings.h>
#include <unistd.h>

namespace {

size_t writeStrCb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(static_cast<char*>(ptr), size * nmemb);
    return size * nmemb;
}

struct DlState {
    FILE* fp = nullptr;
    uint64_t written = 0;
    uint64_t total = 0;
    SelfUpdateProgressFn cb;
};

size_t writeFileCb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* st = static_cast<DlState*>(userdata);
    size_t wr = fwrite(ptr, size, nmemb, st->fp);
    st->written += wr;
    if (st->cb) st->cb(st->written, st->total);
    return wr;
}

void parseSemver(const std::string& raw, int& maj, int& min, int& pat) {
    maj = min = pat = 0;
    const char* p = raw.c_str();
    if (*p == 'v' || *p == 'V') p++;
    sscanf(p, "%d.%d.%d", &maj, &min, &pat);
}

bool isNewerVersion(const std::string& latest, const std::string& current) {
    int lm, ln, lp, cm, cn, cp;
    parseSemver(latest, lm, ln, lp);
    parseSemver(current, cm, cn, cp);
    if (lm != cm) return lm > cm;
    if (ln != cn) return ln > cn;
    return lp > cp;
}

bool endsWithNro(const std::string& s) {
    return s.size() >= 4 && strcasecmp(s.c_str() + s.size() - 4, ".nro") == 0;
}

} // namespace

bool checkGithubSelfUpdate(const std::string& owner_repo,
                           const std::string& current_version,
                           SelfUpdateInfo& out_info) {
    out_info = {};
    CURL* curl = curl_easy_init();
    if (!curl) return false;

    std::string url = "https://api.github.com/repos/" + owner_repo + "/releases/latest";
    std::string resp;
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Accept: application/vnd.github+json");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "SwitchNaMao-AutoUpdater/1.0");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeStrCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK || http_code != 200 || resp.empty()) {
        return false;
    }

    json_error_t jerr;
    json_t* root = json_loads(resp.c_str(), 0, &jerr);
    if (!root) return false;

    json_t* tag = json_object_get(root, "tag_name");
    json_t* assets = json_object_get(root, "assets");
    if (!tag || !json_is_string(tag) || !assets || !json_is_array(assets)) {
        json_decref(root);
        return false;
    }

    std::string latest_tag = json_string_value(tag);
    if (!isNewerVersion(latest_tag, current_version)) {
        json_decref(root);
        return true; // Checked OK, already up to date
    }

    size_t idx = 0;
    json_t* asset = nullptr;
    json_array_foreach(assets, idx, asset) {
        if (!json_is_object(asset)) continue;
        json_t* jname = json_object_get(asset, "name");
        json_t* jdl = json_object_get(asset, "browser_download_url");
        json_t* jsz = json_object_get(asset, "size");
        if (jname && json_is_string(jname) && jdl && json_is_string(jdl)) {
            if (endsWithNro(json_string_value(jname))) {
                out_info.available = true;
                out_info.latest_version = latest_tag;
                out_info.download_url = json_string_value(jdl);
                if (jsz && json_is_integer(jsz)) {
                    out_info.asset_size = static_cast<uint64_t>(json_integer_value(jsz));
                }
                break;
            }
        }
    }

    json_decref(root);
    return true;
}

bool applyGithubSelfUpdate(const SelfUpdateInfo& info,
                           const std::string& target_nro_path,
                           SelfUpdateProgressFn progress,
                           std::string& error_out) {
    if (!info.available || info.download_url.empty()) {
        error_out = "Nenhuma atualização disponível.";
        return false;
    }

    std::string tmp_path = target_nro_path + ".new";
    FILE* fp = fopen(tmp_path.c_str(), "wb");
    if (!fp) {
        error_out = "Não foi possível criar arquivo temporário para update.";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        unlink(tmp_path.c_str());
        error_out = "Falha ao inicializar libcurl.";
        return false;
    }

    DlState st{ fp, 0, info.asset_size, progress };
    curl_easy_setopt(curl, CURLOPT_URL, info.download_url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "SwitchNaMao-AutoUpdater/1.0");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeFileCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &st);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);
    fclose(fp);

    if (res != CURLE_OK || http_code != 200 || st.written < 65536) {
        unlink(tmp_path.c_str());
        error_out = "Falha ao baixar atualização (HTTP " + std::to_string(http_code) + ")";
        return false;
    }

    // Verify NRO0 magic header @0x10 before replacing self!
    FILE* chk = fopen(tmp_path.c_str(), "rb");
    bool valid_nro = false;
    if (chk) {
        unsigned char hdr[0x14] = {0};
        if (fread(hdr, 1, sizeof(hdr), chk) == sizeof(hdr) && memcmp(hdr + 0x10, "NRO0", 4) == 0) {
            valid_nro = true;
        }
        fclose(chk);
    }
    if (!valid_nro) {
        unlink(tmp_path.c_str());
        error_out = "Arquivo baixado não é um .nro válido.";
        return false;
    }

    unlink(target_nro_path.c_str());
    if (rename(tmp_path.c_str(), target_nro_path.c_str()) != 0) {
        error_out = "Erro ao substituir .nro atual.";
        return false;
    }
    return true;
}

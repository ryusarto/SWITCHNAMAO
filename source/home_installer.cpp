#include "home_installer.hpp"

#include "forwarder.hpp"
#include "forwarder/ns_ex.hpp"
#include "forwarder/nx_types.hpp"

#include <switch.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// Minimal ES IPC for ticket import (same as PortNX / Awoo)
Service g_esSrv;

Result esInitLocal() {
    return smGetService(&g_esSrv, "es");
}

void esExitLocal() {
    serviceClose(&g_esSrv);
}

Result esImportTicketLocal(const void* tik_buf, size_t tik_size, const void* cert_buf, size_t cert_size) {
    return serviceDispatch(&g_esSrv, 1,
        .buffer_attrs = {
            SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
            SfBufferAttr_HipcMapAlias | SfBufferAttr_In,
        },
        .buffers = {
            { tik_buf, tik_size },
            { cert_buf, cert_size },
        },
    );
}

struct Pfs0Header {
    u32 magic;
    u32 num_files;
    u32 string_table_size;
    u32 reserved;
};

struct Pfs0FileEntry {
    u64 offset;
    u64 size;
    u32 string_offset;
    u32 reserved;
};

struct Pfs0Item {
    std::string name;
    u64 offset;
    u64 size;
};

struct PackagedContentMetaHeader {
    u64 title_id;
    u32 version;
    u8 type;
    u8 reserved1;
    u16 extended_header_size;
    u16 content_count;
    u16 content_meta_count;
    u8 attributes;
    u8 reserved2[3];
    u32 required_download_system_version;
    u32 reserved3;
};
static_assert(sizeof(PackagedContentMetaHeader) == 0x20);

bool endsWithCi(const std::string& s, const char* suf) {
    size_t sl = strlen(suf);
    if (s.size() < sl) return false;
    return strcasecmp(s.c_str() + s.size() - sl, suf) == 0;
}

NcmContentId ncaIdFromHex(const std::string& filename) {
    NcmContentId id{};
    for (size_t i = 0; i < 16 && (i * 2 + 1) < filename.size(); i++) {
        unsigned int val = 0;
        sscanf(filename.c_str() + i * 2, "%02x", &val);
        id.c[i] = static_cast<u8>(val);
    }
    return id;
}

bool readCnmtBytesFromNca(NcmContentStorage* cs, const NcmContentId& nca_id, std::vector<u8>& out) {
    out.clear();
    char nca_path[FS_MAX_PATH] = {0};
    if (R_FAILED(ncmContentStorageGetPath(cs, nca_path, sizeof(nca_path), &nca_id))) {
        return false;
    }

    FsFileSystem fs;
    if (R_FAILED(fsOpenFileSystemWithId(&fs, 0, FsFileSystemType_ContentMeta, nca_path, FsContentAttributes_All))) {
        return false;
    }

    FsDir dir;
    if (R_FAILED(fsFsOpenDirectory(&fs, "/", FsDirOpenMode_ReadFiles, &dir))) {
        fsFsClose(&fs);
        return false;
    }

    FsDirectoryEntry dent{};
    s64 read_cnt = 0;
    Result rc = fsDirRead(&dir, &read_cnt, 1, &dent);
    fsDirClose(&dir);
    if (R_FAILED(rc) || read_cnt <= 0) {
        fsFsClose(&fs);
        return false;
    }

    char cnmt_path[FS_MAX_PATH + 1];
    snprintf(cnmt_path, sizeof(cnmt_path), "/%s", dent.name);

    FsFile f;
    if (R_FAILED(fsFsOpenFile(&fs, cnmt_path, FsOpenMode_Read, &f))) {
        fsFsClose(&fs);
        return false;
    }

    s64 sz = 0;
    if (R_FAILED(fsFileGetSize(&f, &sz)) || sz <= 0 || sz > 16 * 1024 * 1024) {
        fsFileClose(&f);
        fsFsClose(&fs);
        return false;
    }

    out.resize(static_cast<size_t>(sz));
    u64 bytes_read = 0;
    rc = fsFileRead(&f, 0, out.data(), out.size(), FsReadOption_None, &bytes_read);
    fsFileClose(&f);
    fsFsClose(&fs);

    if (R_FAILED(rc) || bytes_read != static_cast<u64>(sz)) {
        out.clear();
        return false;
    }
    return true;
}

template <typename T>
void appendVal(std::vector<u8>& buf, const T& val) {
    const u8* p = reinterpret_cast<const u8*>(&val);
    buf.insert(buf.end(), p, p + sizeof(T));
}

bool buildInstallContentMeta(const std::vector<u8>& cnmt_bytes,
                             const NcmContentInfo& cnmt_info,
                             NcmContentMetaKey& out_key,
                             u64& out_base_tid,
                             std::vector<u8>& out_meta) {
    if (cnmt_bytes.size() < sizeof(PackagedContentMetaHeader)) return false;

    PackagedContentMetaHeader hdr{};
    memcpy(&hdr, cnmt_bytes.data(), sizeof(hdr));

    out_key = {};
    out_key.id = hdr.title_id;
    out_key.version = hdr.version;
    out_key.type = hdr.type;

    out_base_tid = hdr.title_id;
    if (hdr.type == NcmContentMetaType_Patch && (hdr.title_id & 0xFFF) == 0x800) {
        out_base_tid = hdr.title_id ^ 0x800;
    } else if (hdr.type == NcmContentMetaType_AddOnContent) {
        out_base_tid = (hdr.title_id & ~0xFFFULL) - 0x1000;
    }

    const size_t info_offset = sizeof(PackagedContentMetaHeader) + hdr.extended_header_size;
    constexpr size_t kPackagedContentInfoSize = 0x38;

    std::vector<NcmContentInfo> infos;
    for (u16 i = 0; i < hdr.content_count; i++) {
        size_t off = info_offset + i * kPackagedContentInfoSize;
        if (off + kPackagedContentInfoSize > cnmt_bytes.size()) break;
        NcmContentInfo ci{};
        memcpy(&ci, cnmt_bytes.data() + off + 0x20, sizeof(ci));
        if (ci.content_type <= NcmContentType_LegalInformation) {
            infos.push_back(ci);
        }
    }

    out_meta.clear();
    NcmContentMetaHeader mh{};
    mh.extended_header_size = hdr.extended_header_size;
    mh.content_count = static_cast<u16>(infos.size() + 1);
    mh.content_meta_count = hdr.content_meta_count;
    mh.attributes = hdr.attributes;
    mh.storage_id = 0;
    appendVal(out_meta, mh);

    const size_t ext_off = sizeof(PackagedContentMetaHeader);
    if (ext_off + hdr.extended_header_size > cnmt_bytes.size()) return false;

    size_t ext_dst = out_meta.size();
    out_meta.insert(out_meta.end(),
                    cnmt_bytes.begin() + ext_off,
                    cnmt_bytes.begin() + ext_off + hdr.extended_header_size);

    // Ignore required firmware version (same as PortNX)
    if (hdr.extended_header_size >= 12 &&
        (hdr.type == NcmContentMetaType_Application || hdr.type == NcmContentMetaType_Patch)) {
        u32 zero = 0;
        memcpy(out_meta.data() + ext_dst + 8, &zero, sizeof(zero));
    }

    appendVal(out_meta, cnmt_info);
    for (const auto& ci : infos) {
        appendVal(out_meta, ci);
    }

    if (hdr.type == NcmContentMetaType_Patch && hdr.extended_header_size >= sizeof(NcmPatchMetaExtendedHeader)) {
        NcmPatchMetaExtendedHeader pext{};
        memcpy(&pext, cnmt_bytes.data() + ext_off, sizeof(pext));
        if (pext.extended_data_size > 0) {
            out_meta.resize(out_meta.size() + pext.extended_data_size, 0);
        }
    }

    return true;
}

} // namespace

bool installNroForwarderToHome(const std::string& nro_path,
                               HomeInstallProgressFn progress,
                               std::string& installed_name_out,
                               uint64_t& installed_tid_out,
                               std::string& error_out) {
    installed_tid_out = 0;
    fwd::Config cfg;
    Result rc = fwd::configFromNro(nro_path, cfg);
    if (R_FAILED(rc)) {
        error_out = "Falha ao ler metadados do .nro: " + fwd::resultToString(rc);
        return false;
    }
    installed_name_out = cfg.name;

    rc = fwd::install(cfg, [&](int step, int total) {
        if (progress) {
            progress(step, total, "Instalando ícone na Home: " + cfg.name);
        }
    }, NcmStorageId_SdCard);

    if (R_FAILED(rc)) {
        error_out = "Erro ao instalar forwarder na Home: " + fwd::resultToString(rc);
        return false;
    }

    // Derive exact forwarder TID (same SHA-256 formula as fwd::install)
    std::string norm = cfg.nro_path;
    if (norm.rfind("sdmc:", 0) == 0) norm = norm.substr(5);
    u64 hash_data[SHA256_HASH_SIZE / sizeof(u64)] = {};
    std::string hash_input = norm + norm;
    sha256CalculateHash(hash_data, hash_input.data(), hash_input.length());
    installed_tid_out = 0x0500000000000000ULL | (hash_data[0] & 0x00FFFFFFFFFFF000ULL);
    return true;
}

bool installNspToHome(const std::string& nsp_path,
                      HomeInstallProgressFn progress,
                      uint64_t& installed_tid_out,
                      std::string& error_out) {
    installed_tid_out = 0;
    FILE* fp = fopen(nsp_path.c_str(), "rb");
    if (!fp) {
        error_out = "Não foi possível abrir o arquivo .nsp";
        return false;
    }

    Pfs0Header hdr{};
    if (fread(&hdr, 1, sizeof(hdr), fp) != sizeof(hdr) || hdr.magic != 0x30534650U || hdr.num_files == 0 || hdr.num_files > 512) {
        fclose(fp);
        error_out = "Arquivo .nsp inválido (cabeçalho PFS0 corrompido)";
        return false;
    }

    std::vector<Pfs0FileEntry> entries(hdr.num_files);
    if (fread(entries.data(), sizeof(Pfs0FileEntry), hdr.num_files, fp) != hdr.num_files) {
        fclose(fp);
        error_out = "Erro ao ler tabela de arquivos do .nsp";
        return false;
    }

    std::vector<char> str_tbl(hdr.string_table_size + 1, 0);
    if (fread(str_tbl.data(), 1, hdr.string_table_size, fp) != hdr.string_table_size) {
        fclose(fp);
        error_out = "Erro ao ler nomes do .nsp";
        return false;
    }

    u64 data_start = sizeof(Pfs0Header) + static_cast<u64>(hdr.num_files) * sizeof(Pfs0FileEntry) + hdr.string_table_size;

    std::vector<Pfs0Item> ncas;
    const Pfs0Item* tik_item = nullptr;
    const Pfs0Item* cert_item = nullptr;
    std::vector<Pfs0Item> all_items;
    all_items.reserve(hdr.num_files);

    for (u32 i = 0; i < hdr.num_files; i++) {
        if (entries[i].string_offset >= hdr.string_table_size) continue;
        Pfs0Item item;
        item.name = std::string(str_tbl.data() + entries[i].string_offset);
        item.offset = data_start + entries[i].offset;
        item.size = entries[i].size;
        all_items.push_back(item);
    }

    for (const auto& it : all_items) {
        if (endsWithCi(it.name, ".nca")) ncas.push_back(it);
        else if (endsWithCi(it.name, ".tik")) tik_item = &it;
        else if (endsWithCi(it.name, ".cert")) cert_item = &it;
    }

    if (ncas.empty()) {
        fclose(fp);
        error_out = "Nenhum NCA encontrado dentro do .nsp";
        return false;
    }

    // Import ticket if present in NSP
    if (tik_item && cert_item && tik_item->size > 0 && cert_item->size > 0 &&
        tik_item->size < 65536 && cert_item->size < 65536) {
        std::vector<u8> tik(tik_item->size), cert(cert_item->size);
        fseeko(fp, static_cast<off_t>(tik_item->offset), SEEK_SET);
        bool ok_tik = (fread(tik.data(), 1, tik.size(), fp) == tik.size());
        fseeko(fp, static_cast<off_t>(cert_item->offset), SEEK_SET);
        bool ok_cert = (fread(cert.data(), 1, cert.size(), fp) == cert.size());
        if (ok_tik && ok_cert && R_SUCCEEDED(esInitLocal())) {
            esImportTicketLocal(tik.data(), tik.size(), cert.data(), cert.size());
            esExitLocal();
        }
    }

    if (R_FAILED(ncmInitialize())) {
        fclose(fp);
        error_out = "Falha ao inicializar serviço NCM";
        return false;
    }
    if (R_FAILED(fwd::ns_ex::Initialize())) {
        ncmExit();
        fclose(fp);
        error_out = "Falha ao inicializar serviço NS";
        return false;
    }

    NcmContentStorage cs;
    NcmContentMetaDatabase db;
    if (R_FAILED(ncmOpenContentStorage(&cs, NcmStorageId_SdCard))) {
        fwd::ns_ex::Exit();
        ncmExit();
        fclose(fp);
        error_out = "Falha ao abrir NcmContentStorage (SD)";
        return false;
    }
    if (R_FAILED(ncmOpenContentMetaDatabase(&db, NcmStorageId_SdCard))) {
        ncmContentStorageClose(&cs);
        fwd::ns_ex::Exit();
        ncmExit();
        fclose(fp);
        error_out = "Falha ao abrir NcmContentMetaDatabase (SD)";
        return false;
    }

    const size_t chunk_sz = 1024 * 1024;
    std::vector<u8> buf(chunk_sz);
    std::vector<std::pair<NcmContentId, u64>> cnmt_ncas;

    int total_steps = static_cast<int>(ncas.size()) + 2;
    bool ok = true;

    for (size_t idx = 0; idx < ncas.size(); idx++) {
        const auto& nca = ncas[idx];
        if (progress) {
            progress(static_cast<int>(idx) + 1, total_steps, "Instalando NCA: " + nca.name);
        }

        NcmContentId cid = ncaIdFromHex(nca.name);
        NcmPlaceHolderId pid{};
        if (R_FAILED(ncmContentStorageGeneratePlaceHolderId(&cs, &pid))) {
            error_out = "Falha ao gerar placeholder NCM";
            ok = false;
            break;
        }
        ncmContentStorageDeletePlaceHolder(&cs, &pid);
        if (R_FAILED(ncmContentStorageCreatePlaceHolder(&cs, &cid, &pid, static_cast<s64>(nca.size)))) {
            error_out = "Falha ao criar placeholder NCM (SD cheio?)";
            ok = false;
            break;
        }

        fseeko(fp, static_cast<off_t>(nca.offset), SEEK_SET);
        u64 written = 0;
        while (written < nca.size) {
            size_t to_read = static_cast<size_t>(std::min<u64>(chunk_sz, nca.size - written));
            size_t got = fread(buf.data(), 1, to_read, fp);
            if (got == 0) {
                error_out = "Erro ao ler dados do .nsp";
                ok = false;
                break;
            }
            if (R_FAILED(ncmContentStorageWritePlaceHolder(&cs, &pid, static_cast<s64>(written), buf.data(), got))) {
                error_out = "Erro ao gravar NCA no armazenamento do Switch";
                ok = false;
                break;
            }
            written += got;
        }
        if (!ok) {
            ncmContentStorageDeletePlaceHolder(&cs, &pid);
            break;
        }

        ncmContentStorageDelete(&cs, &cid);
        if (R_FAILED(ncmContentStorageRegister(&cs, &cid, &pid))) {
            ncmContentStorageDeletePlaceHolder(&cs, &pid);
            error_out = "Falha ao registrar NCA no NCM";
            ok = false;
            break;
        }

        if (endsWithCi(nca.name, ".cnmt.nca")) {
            cnmt_ncas.push_back({cid, nca.size});
        }
    }

    if (ok && cnmt_ncas.empty()) {
        error_out = "NSP sem arquivo .cnmt.nca";
        ok = false;
    }

    if (ok) {
        if (progress) {
            progress(total_steps - 1, total_steps, "Registrando título na Home do Switch...");
        }
        for (const auto& [cnmt_id, cnmt_size] : cnmt_ncas) {
            std::vector<u8> cnmt_bytes;
            if (!readCnmtBytesFromNca(&cs, cnmt_id, cnmt_bytes)) {
                error_out = "Falha ao ler metadados CNMT do .nsp";
                ok = false;
                break;
            }

            NcmContentInfo cnmt_info{};
            cnmt_info.content_id = cnmt_id;
            ncmU64ToContentInfoSize(cnmt_size, &cnmt_info);
            cnmt_info.content_type = NcmContentType_Meta;

            NcmContentMetaKey meta_key{};
            u64 base_tid = 0;
            std::vector<u8> install_meta;
            if (!buildInstallContentMeta(cnmt_bytes, cnmt_info, meta_key, base_tid, install_meta)) {
                error_out = "Falha ao montar ContentMeta do .nsp";
                ok = false;
                break;
            }

            if (R_FAILED(ncmContentMetaDatabaseSet(&db, &meta_key, install_meta.data(), install_meta.size()))) {
                error_out = "Falha ao gravar ContentMeta no NCM";
                ok = false;
                break;
            }
            if (R_FAILED(ncmContentMetaDatabaseCommit(&db))) {
                error_out = "Falha ao confirmar banco NCM";
                ok = false;
                break;
            }

            fwd::ContentStorageRecord rec{};
            rec.key = meta_key;
            rec.storage_id = NcmStorageId_SdCard;
            fwd::ns_ex::PushApplicationRecord(base_tid, &rec, 1);
            fwd::ns_ex::InvalidateApplicationControlCache(base_tid);
            if (installed_tid_out == 0) installed_tid_out = base_tid;
        }
    }

    ncmContentMetaDatabaseClose(&db);
    ncmContentStorageClose(&cs);
    fwd::ns_ex::Exit();
    ncmExit();
    fclose(fp);
    return ok;
}

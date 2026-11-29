// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "binder.h"
#include "core/core.h"
#include "core/file_sys/fs_filesystem.h"
#include "core/file_sys/patch_manager.h"
#include "core/loader/loader.h"
#include "core/loader/nro.h"
#include "native.h"

struct RomMetadata {
    std::string title;
    u64 programId;
    std::string developer;
    std::string version;
    std::vector<u8> icon;
    bool isHomebrew;
};

ankerl::unordered_dense::map<std::string, RomMetadata> m_rom_metadata_cache;

RomMetadata CacheRomMetadata(const std::string& path) {
    const auto file =
        Core::GetGameFileFromPath(EmulationSession::GetInstance().System().GetFilesystem(), path);
    auto loader = Loader::GetLoader(EmulationSession::GetInstance().System(), file, 0, 0);

    RomMetadata entry;
    loader->ReadTitle(entry.title);
    loader->ReadProgramId(entry.programId);
    loader->ReadIcon(entry.icon);

    const FileSys::PatchManager pm{
        entry.programId, EmulationSession::GetInstance().System().GetFileSystemController(),
        EmulationSession::GetInstance().System().GetContentProvider()};
    const auto control = pm.GetControlMetadata();

    if (control.first != nullptr) {
        entry.developer = control.first->GetDeveloperName();
        entry.version = control.first->GetVersionString();
    } else {
        FileSys::NACP nacp;
        if (loader->ReadControlData(nacp) == Loader::ResultStatus::Success) {
            entry.developer = nacp.GetDeveloperName();
        } else {
            entry.developer = "";
        }

        entry.version = "1.0.0";
    }

    if (loader->GetFileType() == Loader::FileType::NRO) {
        auto loader_nro = reinterpret_cast<Loader::AppLoader_NRO*>(loader.get());
        entry.isHomebrew = loader_nro->IsHomebrew();
    } else {
        entry.isHomebrew = false;
    }

    m_rom_metadata_cache[path] = entry;

    return entry;
}

RomMetadata GetRomMetadata(const std::string& path, bool reload = false) {
    if (reload) {
        return CacheRomMetadata(path);
    }

    if (auto search = m_rom_metadata_cache.find(path); search != m_rom_metadata_cache.end()) {
        return search->second;
    }

    return CacheRomMetadata(path);
}

void Binder::GameMetadata_getIsValid(const std::string& path, bool* ret) {
    const auto file = EmulationSession::GetInstance().System().GetFilesystem()->OpenFile(
        path, FileSys::OpenMode::Read);
    if (!file) {
        *ret = false;
        return;
    }

    auto loader = Loader::GetLoader(EmulationSession::GetInstance().System(), file);
    if (!loader) {
        *ret = false;
        return;
    }

    const auto file_type = loader->GetFileType();
    if (file_type == Loader::FileType::Unknown || file_type == Loader::FileType::Error) {
        *ret = false;
        return;
    }

    if ((file_type == Loader::FileType::NSP || file_type == Loader::FileType::XCI) &&
        !Loader::IsBootableGameContainer(file, file_type)) {
        *ret = false;
        return;
    }

    u64 program_id = 0;
    Loader::ResultStatus res = loader->ReadProgramId(program_id);
    *ret = res == Loader::ResultStatus::Success;
    return;
}

void Binder::GameMetadata_getTitle(const std::string& path, std::string* ret) {
    *ret = GetRomMetadata(path).title;
    return;
}

void Binder::GameMetadata_getProgramId(const std::string& path, std::string* ret) {
    *ret = std::to_string(GetRomMetadata(path).programId);
    return;
}

void Binder::GameMetadata_getDeveloper(const std::string& path, std::string* ret) {
    *ret = GetRomMetadata(path).developer;
    return;
}

void Binder::GameMetadata_getVersion(const std::string& path, bool reload, std::string* ret) {
    *ret = GetRomMetadata(path, reload).version;
    return;
}

void Binder::GameMetadata_getIcon(const std::string& path, std::vector<uint8_t>* ret) {
    *ret = GetRomMetadata(path).icon;
    return;
}

void Binder::GameMetadata_getIsHomebrew(const std::string& path, bool* ret) {
    *ret = GetRomMetadata(path).isHomebrew;
    return;
}

void Binder::GameMetadata_resetMetadata() {
    m_rom_metadata_cache.clear();
    return;
}

// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "firmware_manager.h"
#include <filesystem>
#ifdef __ANDROID__
#include <fcntl.h>
#include <unistd.h>
#include "common/os.h"
#endif
#include <common/fs/fs_paths.h>

#include "common/fs/fs.h"
#include "common/fs/path_util.h"

#include "common/logging.h"

#include "core/crypto/key_manager.h"
#include "frontend_common/content_manager.h"

FirmwareManager::KeyInstallResult
FirmwareManager::InstallKeys(std::string location, std::string extension) {
    LOG_INFO(Frontend, "Installing key files from {}", location);

    const auto keys_dir = Common::FS::GetSuyuPath(Common::FS::SuyuPath::KeysDir);

#ifdef __ANDROID__
    if (Common::FS::Android::IsContentUri(location)) {
        // SAF document picked in the Kotlin frontend. The backend process has
        // no JVM, so resolve the document through the frontend over the
        // bootstrap channel (same mechanism as for game files) and stream it
        // into the keys directory. The display-name extension check happens in
        // the Kotlin frontend before this call, mirroring the old JNI flow;
        // here `extension` doubles as the destination file name.
        const auto destination = keys_dir / extension;
        const int source_fd =
            Common::FS::Android::OpenContentUri(location, Common::FS::Android::OpenMode::Read);
        if (source_fd < 0) {
            LOG_ERROR(Frontend, "Failed to open content URI {}", location);
            return ErrorFailedCopy;
        }

        const int dest_fd =
            open(destination.c_str(), O_WRONLY | O_CREAT | O_TRUNC, S_IRUSR | S_IWUSR);
        if (dest_fd < 0) {
            LOG_ERROR(Frontend, "Failed to create {}", destination.string());
            close(source_fd);
            return ErrorFailedCopy;
        }

        char buffer[64 * 1024];
        ssize_t count;
        bool failed = false;
        while ((count = read(source_fd, buffer, sizeof(buffer))) > 0) {
            if (write(dest_fd, buffer, static_cast<size_t>(count)) != count) {
                failed = true;
                break;
            }
        }
        failed = failed || count < 0;
        close(dest_fd);
        close(source_fd);

        if (failed) {
            LOG_ERROR(Frontend, "Failed to copy content URI {} to {}", location,
                      destination.string());
            return ErrorFailedCopy;
        }
    } else {
#endif
    if (!location.ends_with(extension)) {
        return ErrorWrongFilename;
    }

    bool prod_keys_found = false;

    const std::filesystem::path prod_key_path = location;
    const std::filesystem::path key_source_path = prod_key_path.parent_path();

    if (!Common::FS::IsDir(key_source_path)) {
        return InvalidDir;
    }

    std::vector<std::filesystem::path> source_key_files;

    if (Common::FS::Exists(prod_key_path)) {
        prod_keys_found = true;
        source_key_files.emplace_back(prod_key_path);
    }

    if (Common::FS::Exists(key_source_path / "title.keys")) {
        source_key_files.emplace_back(key_source_path / "title.keys");
    }

    if (Common::FS::Exists(key_source_path / "key_retail.bin")) {
        source_key_files.emplace_back(key_source_path / "key_retail.bin");
    }

    if (source_key_files.empty() || !prod_keys_found) {
        return ErrorWrongFilename;
    }

    for (const auto &key_file : source_key_files) {
        std::filesystem::path destination_key_file = keys_dir / key_file.filename();
        if (!std::filesystem::copy_file(key_file,
                                        destination_key_file,
                                        std::filesystem::copy_options::overwrite_existing)) {
            LOG_ERROR(Frontend,
                      "Failed to copy file {} to {}",
                      key_file.string(),
                      destination_key_file.string());
            return ErrorFailedCopy;
        }
    }
#ifdef __ANDROID__
    }
#endif

    // Reinitialize the key manager
    Core::Crypto::KeyManager::Instance().ReloadKeys();

    if (ContentManager::AreKeysPresent()) {
        return Success;
    }

    // Let the frontend handle everything else
    return ErrorFailedInit;
}

FirmwareManager::FirmwareCheckResult FirmwareManager::VerifyFirmware(Core::System &system) {
    if (!CheckFirmwarePresence(system)) {
        return ErrorFirmwareMissing;
    } else {
        const auto pair = GetFirmwareVersion(system);
        const auto result = pair.second;

        if (result.IsError()) {
            LOG_INFO(Frontend, "Unable to read firmware");
            return ErrorFirmwareCorrupted;
        }
    }

    return FirmwareGood;
}

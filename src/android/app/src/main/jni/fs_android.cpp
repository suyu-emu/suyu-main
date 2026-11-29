// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "frontend_client.h"
#include "common/assert.h"
#include "fs_android.h"
#include "common/string_util.h"

namespace Common::FS::Android {

bool IsContentUri(const std::string& path) {
    constexpr std::string_view prefix = "content://";
    if (path.size() < prefix.size()) [[unlikely]] {
        return false;
    }

    return path.find(prefix) == 0;
}

s32 OpenContentUri(const std::string& filepath, OpenMode openmode) {
    const char* mode = "";
    switch (openmode) {
    case OpenMode::Read:
        mode = "r";
        break;
    default:
        UNIMPLEMENTED();
        return -1;
    }

    int result = -1;
    FrontendClient::Instance().NativeLibrary_openContentUri(
        filepath, mode, reinterpret_cast<int64_t>(&result));
    return result;
}

u64 GetSize(const std::string& filepath) {
    int64_t res = 0;
    FrontendClient::Instance().NativeLibrary_getSize(filepath, &res);
    return static_cast<u64>(res);
}

bool IsDirectory(const std::string& filepath) {
    bool res = false;
    FrontendClient::Instance().NativeLibrary_isDirectory(filepath, &res);
    return res;
}

bool Exists(const std::string& filepath) {
    bool res = false;
    FrontendClient::Instance().NativeLibrary_exists(filepath, &res);
    return res;
}

std::string GetParentDirectory(const std::string& filepath) {
    std::string res;
    FrontendClient::Instance().NativeLibrary_getParentDirectory(filepath, &res);
    return res;
}

std::string GetFilename(const std::string& filepath) {
    std::string res;
    FrontendClient::Instance().NativeLibrary_getFilename(filepath, &res);
    return res;
}

} // namespace Common::FS::Android

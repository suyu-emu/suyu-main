// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <string>

#include "binder.h"
#include "android_config.h"
#include "android_settings.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "frontend_common/config.h"
#include "frontend_common/settings_generator.h"
#include "native.h"

std::unique_ptr<AndroidConfig> global_config;
std::unique_ptr<AndroidConfig> per_game_config;

template <typename T>
Settings::Setting<T>* getSetting(const std::string& key) {
    auto basic_setting = Settings::values.linkage.by_key[key];
    if (basic_setting != 0) {
        return static_cast<Settings::Setting<T>*>(basic_setting);
    }
    auto basic_android_setting = AndroidSettings::values.linkage.by_key[key];
    if (basic_android_setting != 0) {
        return static_cast<Settings::Setting<T>*>(basic_android_setting);
    }
    LOG_ERROR(Frontend, "[Android Native] Could not find setting - {}", key);
    return nullptr;
}

void Binder::NativeConfig_initializeGlobalConfig() {
    global_config = std::make_unique<AndroidConfig>();
    FrontendCommon::GenerateSettings();
    return;
}

void Binder::NativeConfig_unloadGlobalConfig() {
    global_config.reset();
    return;
}

void Binder::NativeConfig_reloadGlobalConfig() {
    global_config->AndroidConfig::ReloadAllValues();
    return;
}

void Binder::NativeConfig_saveGlobalConfig() {
    global_config->AndroidConfig::SaveAllValues();
    return;
}

void Binder::NativeConfig_initializePerGameConfig(const std::string& programId, const std::string& fileName) {
    auto program_id = EmulationSession::GetProgramId(programId);
    const auto config_file_name = program_id == 0 ? fileName : fmt::format("{:016X}", program_id);
    per_game_config =
        std::make_unique<AndroidConfig>(config_file_name, Config::ConfigType::PerGameConfig);
    return;
}

void Binder::NativeConfig_isPerGameConfigLoaded(bool* ret) {
    *ret = per_game_config != nullptr;
    return;
}

void Binder::NativeConfig_savePerGameConfig() {
    per_game_config->AndroidConfig::SaveAllValues();
    return;
}

void Binder::NativeConfig_unloadPerGameConfig() {
    per_game_config.reset();
    return;
}

void Binder::NativeConfig_getBoolean(const std::string& key, bool needsGlobal, bool* ret) {
    auto setting = getSetting<bool>(key);
    *ret = nullptr != setting && setting->GetValue(needsGlobal);
    return;
}

void Binder::NativeConfig_setBoolean(const std::string& key, bool value) {
    if (auto setting = getSetting<bool>(key)) {
        setting->SetValue(value);
    }
    return;
}

void Binder::NativeConfig_getByte(const std::string& key, bool needsGlobal, int8_t* ret) {
    auto setting = getSetting<u8>(key);
    *ret = !setting ? -1 : static_cast<int8_t>(setting->GetValue(needsGlobal));
    return;
}

void Binder::NativeConfig_setByte(const std::string& key, int8_t value) {
    if (auto setting = getSetting<u8>(key)) {
        setting->SetValue(static_cast<u8>(value));
    }
    return;
}

void Binder::NativeConfig_getShort(const std::string& key, bool needsGlobal, char16_t* ret) {
    auto setting = getSetting<u16>(key);
    *ret = !setting ? static_cast<char16_t>(-1) : static_cast<char16_t>(setting->GetValue(needsGlobal));
    return;
}

void Binder::NativeConfig_setShort(const std::string& key, char16_t value) {
    if (auto setting = getSetting<u16>(key)) {
        setting->SetValue(static_cast<u16>(value));
    }
    return;
}

void Binder::NativeConfig_getInt(const std::string& key, bool needsGlobal, int32_t* ret) {
    auto setting = getSetting<int>(key);
    *ret = !setting ? -1 : setting->GetValue(needsGlobal);
    return;
}

void Binder::NativeConfig_setInt(const std::string& key, int32_t value) {
    if (auto setting = getSetting<int>(key)) {
        setting->SetValue(value);
    }
    return;
}

void Binder::NativeConfig_getFloat(const std::string& key, bool needsGlobal, float* ret) {
    auto setting = getSetting<float>(key);
    *ret = !setting ? -1.0f : setting->GetValue(needsGlobal);
    return;
}

void Binder::NativeConfig_setFloat(const std::string& key, float value) {
    if (auto setting = getSetting<float>(key)) {
        setting->SetValue(value);
    }
    return;
}

void Binder::NativeConfig_getLong(const std::string& key, bool needsGlobal, int64_t* ret) {
    auto setting = getSetting<s64>(key);
    *ret = !setting ? -1L : setting->GetValue(needsGlobal);
    return;
}

void Binder::NativeConfig_setLong(const std::string& key, int64_t value) {
    if (auto setting = getSetting<s64>(key)) {
        setting->SetValue(value);
    }
    return;
}

void Binder::NativeConfig_getString(const std::string& key, bool needsGlobal, std::string* ret) {
    auto setting = getSetting<std::string>(key);
    *ret = !setting ? "" : setting->GetValue(needsGlobal);
    return;
}

void Binder::NativeConfig_setString(const std::string& key, const std::string& value) {
    if (auto setting = getSetting<std::string>(key)) {
        setting->SetValue(value);
    }
    return;
}

void Binder::NativeConfig_getIsRuntimeModifiable(const std::string& key, bool* ret) {
    auto setting = getSetting<std::string>(key);
    *ret = !setting || setting->RuntimeModifiable();
    return;
}

void Binder::NativeConfig_getPairedSettingKey(const std::string& key, std::string* ret) {
    if (auto setting = getSetting<std::string>(key)) {
        if (auto paired = setting->PairedSetting()) {
            *ret = paired->GetLabel();
            return;
        }
    }
    *ret = "";
    return;
}

void Binder::NativeConfig_getIsSwitchable(const std::string& key, bool* ret) {
    auto setting = getSetting<std::string>(key);
    *ret = setting != nullptr && setting->Switchable();
    return;
}

void Binder::NativeConfig_usingGlobal(const std::string& key, bool* ret) {
    auto setting = getSetting<std::string>(key);
    *ret = !setting || setting->UsingGlobal();
    return;
}

void Binder::NativeConfig_setGlobal(const std::string& key, bool global) {
    if (auto setting = getSetting<std::string>(key)) {
        setting->SetGlobal(global);
    }
    return;
}

void Binder::NativeConfig_getIsSaveable(const std::string& key, bool* ret) {
    auto setting = getSetting<std::string>(key);
    *ret = setting != nullptr && setting->Save();
    return;
}

void Binder::NativeConfig_getDefaultToString(const std::string& key, std::string* ret) {
    auto setting = getSetting<std::string>(key);
    *ret = !setting ? "" : setting->DefaultToString();
    return;
}

void Binder::NativeConfig_getGameDirs(std::vector<AndroidSettings::GameDir>* ret) {
    *ret = AndroidSettings::values.game_dirs;
    return;
}

void Binder::NativeConfig_setGameDirs(const std::vector<AndroidSettings::GameDir>& dirs) {
    AndroidSettings::values.game_dirs = dirs;
    return;
}

void Binder::NativeConfig_addGameDir(const AndroidSettings::GameDir& dir) {
    AndroidSettings::values.game_dirs.push_back(dir);
    return;
}

void Binder::NativeConfig_getDisabledAddons(const std::string& programId, std::vector<std::string>* ret) {
    auto program_id = EmulationSession::GetProgramId(programId);
    *ret = Settings::values.disabled_addons[program_id];
    return;
}

void Binder::NativeConfig_setDisabledAddons(const std::string& programId, const std::vector<std::string>& disabledAddons) {
    auto program_id = EmulationSession::GetProgramId(programId);
    Settings::values.disabled_addons[program_id] = disabledAddons;
    return;
}

void Binder::NativeConfig_getOverlayControlData(std::vector<AndroidSettings::OverlayControlData>* ret) {
    *ret = AndroidSettings::values.overlay_control_data;
    return;
}

void Binder::NativeConfig_setOverlayControlData(const std::vector<AndroidSettings::OverlayControlData>& overlayControlData) {
    AndroidSettings::values.overlay_control_data = overlayControlData;
    return;
}

void Binder::NativeConfig_getInputSettings(bool global, std::array<Settings::PlayerInput, 10>* ret) {
    Settings::values.players.SetGlobal(global);
    *ret = Settings::values.players.GetValue();
    return;
}

void Binder::NativeConfig_setInputSettings(const std::array<Settings::PlayerInput, 10>& value, bool global) {
    Settings::values.players.GetValue(global) = value;
    return;
}

void Binder::NativeConfig_saveControlPlayerValues() {
    Settings::values.players.SetGlobal(false);

    // Clear all controls from the config in case the user reverted back to globals
    per_game_config->ClearControlPlayerValues();
    for (size_t index = 0; index < Settings::values.players.GetValue().size(); ++index) {
        per_game_config->SaveAndroidControlPlayerValues(index);
    }
    return;
}

void Binder::NativeConfig_getSaveDir(std::string* ret) {
    *ret = Common::FS::GetSuyuPathString(Common::FS::SuyuPath::SaveDir);
    return;
}

void Binder::NativeConfig_getDefaultSaveDir(std::string* ret) {
    *ret = Common::FS::GetSuyuPathString(Common::FS::SuyuPath::NANDDir);
    return;
}

void Binder::NativeConfig_setSaveDir(const std::string& path) {
    Common::FS::SetSuyuPath(Common::FS::SuyuPath::SaveDir, path);
    return;
}

void Binder::NativeConfig_getNandDir(std::string* ret) {
    *ret = Common::FS::GetSuyuPathString(Common::FS::SuyuPath::NANDDir);
    return;
}

void Binder::NativeConfig_setNandDir(const std::string& path) {
    Common::FS::SetSuyuPath(Common::FS::SuyuPath::NANDDir, path);
    return;
}

void Binder::NativeConfig_getSdmcDir(std::string* ret) {
    *ret = Common::FS::GetSuyuPathString(Common::FS::SuyuPath::SDMCDir);
    return;
}

void Binder::NativeConfig_setSdmcDir(const std::string& path) {
    Common::FS::SetSuyuPath(Common::FS::SuyuPath::SDMCDir, path);
    return;
}

void Binder::NativeConfig_getExternalContentDirs(std::vector<std::string>* ret) {
    *ret = Settings::values.external_content_dirs;
    return;
}

void Binder::NativeConfig_setExternalContentDirs(const std::vector<std::string>& dirs) {
    Settings::values.external_content_dirs = dirs;
    return;
}

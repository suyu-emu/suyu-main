// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#define VMA_IMPLEMENTATION
#include "video_core/vulkan_common/vma.h"

#include <codecvt>
#include <cstdio>
#include <cstring>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <dlfcn.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <iostream>
#ifdef ARCHITECTURE_arm64
#include <adrenotools/driver.h>
#endif

#include <android/api-level.h>
#include <common/fs/fs.h>
#include <core/file_sys/patch_manager.h>
#include <core/file_sys/savedata_factory.h>
#include <core/loader/nro.h>
#include <frontend_common/content_manager.h>

#include "common/dynamic_library.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/scm_rev.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "common/string_util.h"
#include "frontend_common/play_time_manager.h"
#include "core/constants.h"
#include "core/core.h"
#include "core/cpu_manager.h"
#include "core/crypto/key_manager.h"
#include "core/file_sys/card_image.h"
#include "core/file_sys/content_archive.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/fs_filesystem.h"
#include "core/file_sys/romfs.h"
#include "core/file_sys/nca_metadata.h"
#include "core/file_sys/submission_package.h"
#include "core/file_sys/vfs/vfs.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/frontend/applets/cabinet.h"
#include "core/frontend/applets/controller.h"
#include "core/frontend/applets/error.h"
#include "core/frontend/applets/general.h"
#include "core/frontend/applets/mii_edit.h"
#include "core/frontend/applets/profile_select.h"
#include "core/frontend/applets/software_keyboard.h"
#include "core/frontend/applets/web_browser.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/am/frontend/applets.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/hle/service/set/system_settings_server.h"
#include "core/loader/loader.h"
#include "frontend_common/config.h"
#include "frontend_common/firmware_manager.h"
#ifdef ENABLE_UPDATE_CHECKER
#include "frontend_common/update_checker.h"
#endif
#include "hid_core/frontend/emulated_controller.h"
#include "hid_core/hid_core.h"
#include "hid_core/hid_types.h"
#include "input_common/drivers/virtual_amiibo.h"
#include "input_common/drivers/tas_input.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_vulkan/renderer_vulkan.h"
#include "video_core/capture.h"
#include "video_core/textures/decoders.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_surface.h"
#include "video_core/shader_notify.h"
#include "network/announce_multiplayer_session.h"
#include "binder.h"
#include "frontend_client.h"
#include "multiplayer.h"
#include "native.h"

#define jconst [[maybe_unused]] const auto
#define jauto [[maybe_unused]] auto

using IBackendPatch = NativePatch;

static EmulationSession s_instance;

// Android Multiplayer which can be initialized with parameters
std::unique_ptr<AndroidMultiplayer> multiplayer{nullptr};
std::shared_ptr<Core::AnnounceMultiplayerSession> announce_multiplayer_session;

// Power Status default values
std::atomic<int> g_battery_percentage = {100};
std::atomic<bool> g_is_charging = {false};
std::atomic<bool> g_has_battery = {true};

// playtime
std::unique_ptr<PlayTime::PlayTimeManager> play_time_manager;

EmulationSession::EmulationSession() {
    m_vfs = std::make_shared<FileSys::RealVfsFilesystem>();
}

EmulationSession& EmulationSession::GetInstance() {
    return s_instance;
}

const Core::System& EmulationSession::System() const {
    return m_system;
}

Core::System& EmulationSession::System() {
    return m_system;
}

FileSys::ManualContentProvider* EmulationSession::GetContentProvider() {
    return m_manual_provider.get();
}

InputCommon::InputSubsystem& EmulationSession::GetInputSubsystem() {
    return m_input_subsystem;
}

const EmuWindow_Android& EmulationSession::Window() const {
    return *m_window;
}

EmuWindow_Android& EmulationSession::Window() {
    return *m_window;
}

ANativeWindow* EmulationSession::NativeWindow() const {
    return m_native_window;
}

void EmulationSession::SetNativeWindow(ANativeWindow* native_window) {
    m_native_window = native_window;
}

void EmulationSession::SetBackendWindow(int width, int height) {
    if (width > 0 && height > 0) {
        if (m_backend_window) {
            ANativeWindow* window = m_backend_window->getNativeWindow();
            int w = ANativeWindow_getWidth(window);
            int h = ANativeWindow_getHeight(window);
            if (w == width && h == height) {
                return;
            }
        }
        m_backend_window = std::make_unique<BackendWindow>(width, height);
        SetNativeWindow(m_backend_window->getNativeWindow());
    } else {
        SetNativeWindow(nullptr);
        m_backend_window.reset(nullptr);
    }
}

void EmulationSession::InitializeGpuDriver(const std::string& hook_lib_dir,
                                           const std::string& custom_driver_dir,
                                           const std::string& custom_driver_name,
                                           const std::string& file_redirect_dir) {
#ifdef ARCHITECTURE_arm64
    void* handle{};
    const char* file_redirect_dir_{};
    int featureFlags{};

    // Enable driver file redirection when renderer debugging is enabled.
    if (Settings::values.renderer_debug && file_redirect_dir.size()) {
        featureFlags |= ADRENOTOOLS_DRIVER_FILE_REDIRECT;
        file_redirect_dir_ = file_redirect_dir.c_str();
    }

    // Try to load a custom driver.
    if (custom_driver_name.size()) {
        handle = adrenotools_open_libvulkan(
            RTLD_NOW, featureFlags | ADRENOTOOLS_DRIVER_CUSTOM, nullptr, hook_lib_dir.c_str(),
            custom_driver_dir.c_str(), custom_driver_name.c_str(), file_redirect_dir_, nullptr);
    }

    // Try to load the system driver.
    if (!handle) {
        handle = adrenotools_open_libvulkan(RTLD_NOW, featureFlags, nullptr, hook_lib_dir.c_str(),
                                            nullptr, nullptr, file_redirect_dir_, nullptr);
    }

    m_vulkan_library = std::make_shared<Common::DynamicLibrary>(handle);
#endif
}

bool EmulationSession::IsRunning() const {
    return m_is_running;
}

bool EmulationSession::IsPaused() const {
    return m_is_running && m_is_paused;
}

const Core::PerfStatsResults& EmulationSession::PerfStats() {
    m_perf_stats = m_system.GetAndResetPerfStats();
    return m_perf_stats;
}

int EmulationSession::ShadersBuilding() {
    auto& shader_notify = m_system.GPU().ShaderNotify();
    m_shaders_building = shader_notify.ShadersBuilding();
    return m_shaders_building;
}

void EmulationSession::SurfaceChanged() {
    if (!IsRunning()) {
        return;
    }
    m_window->OnSurfaceChanged(m_native_window);
}

void EmulationSession::ConfigureFilesystemProvider(const std::string& filepath) {
    const auto file = m_system.GetFilesystem()->OpenFile(filepath, FileSys::OpenMode::Read);
    if (!file) {
        return;
    }

    if (m_manual_provider->AddEntriesFromContainer(file)) {
        return;
    }

    auto loader = Loader::GetLoader(m_system, file);
    if (!loader) {
        return;
    }

    const auto file_type = loader->GetFileType();
    if (file_type == Loader::FileType::Unknown || file_type == Loader::FileType::Error) {
        return;
    }

    u64 program_id = 0;
    const auto res2 = loader->ReadProgramId(program_id);
    if (res2 == Loader::ResultStatus::Success && file_type == Loader::FileType::NCA) {
        m_manual_provider->AddEntry(FileSys::TitleType::Application,
                                    FileSys::GetCRTypeFromNCAType(FileSys::NCA{file}.GetType()),
                                    program_id, file);
    }
}

void EmulationSession::ConfigureFilesystemProviderFromGameFolder(const std::string& filepath) {
    if (!Settings::values.ext_content_from_game_dirs.GetValue()) {
        return;
    }
    ConfigureFilesystemProvider(filepath);
}

void EmulationSession::InitializeSystem(bool reload) {
    if (!reload) {
        // Initialize logging system
        Common::Log::Initialize();
        Common::Log::SetColorConsoleBackendEnabled(true);
        Common::Log::Start();

        m_input_subsystem.Initialize();
    }

    // Initialize filesystem.
    m_system.SetFilesystem(m_vfs);
    m_system.GetUserChannel().clear();
    m_manual_provider = std::make_unique<FileSys::ManualContentProvider>();
    m_system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    m_system.RegisterContentProvider(FileSys::ContentProviderUnionSlot::FrontendManual,
                                     m_manual_provider.get());
    m_system.GetFileSystemController().CreateFactories(*m_vfs);
}

void EmulationSession::SetAppletId(int applet_id) {
    m_applet_id = applet_id;
    m_system.GetFrontendAppletHolder().SetCurrentAppletId(
        static_cast<Service::AM::AppletId>(m_applet_id));
}

Core::SystemResultStatus EmulationSession::InitializeEmulation(const std::string& filepath,
                                                               const std::size_t program_index,
                                                               const bool frontend_initiated) {
    std::scoped_lock lock(m_mutex);

    // Create the render window.
    m_window = std::make_unique<EmuWindow_Android>(m_native_window, m_vulkan_library);

    // Initialize system.
    jauto android_keyboard = std::make_unique<Common::Android::SoftwareKeyboard::AndroidKeyboard>();
    m_software_keyboard = android_keyboard.get();
    m_system.SetShuttingDown(false);
    m_system.ApplySettings();
    Settings::LogSettings();
    m_system.HIDCore().ReloadInputDevices();
    m_system.SetFrontendAppletSet({
        nullptr,                     // Amiibo Settings
        nullptr,                     // Controller Selector
        nullptr,                     // Error Display
        nullptr,                     // Mii Editor
        nullptr,                     // Parental Controls
        nullptr,                     // Photo Viewer
        nullptr,                     // Profile Selector
        std::move(android_keyboard), // Software Keyboard
        nullptr,                     // Web Browser
        nullptr,                     // Net Connect
    });

    // Initialize filesystem.
    ConfigureFilesystemProvider(filepath);

    // Load the ROM.
    Service::AM::FrontendAppletParameters params{
        .applet_id = static_cast<Service::AM::AppletId>(m_applet_id),
        .launch_type = frontend_initiated ? Service::AM::LaunchType::FrontendInitiated
                                          : Service::AM::LaunchType::ApplicationInitiated,
        .program_index = static_cast<s32>(program_index),
    };

    m_load_result = m_system.Load(EmulationSession::GetInstance().Window(), filepath, params);
    if (m_load_result != Core::SystemResultStatus::Success) {
        return m_load_result;
    }

    // Complete initialization.
    m_system.GPU().Start();
    m_system.GetCpuManager().OnGpuReady();
    m_system.RegisterExitCallback([&] { HaltEmulation(); });

    // Register an ExecuteProgram callback such that Core can execute a sub-program
    m_system.RegisterExecuteProgramCallback([&](std::size_t program_index_) {
        m_next_program_index = program_index_;
        EmulationSession::GetInstance().HaltEmulation();
    });

    OnEmulationStarted();
    return Core::SystemResultStatus::Success;
}

void EmulationSession::ShutdownEmulation() {
    std::scoped_lock lock(m_mutex);

    if (m_next_program_index != -1) {
        ChangeProgram(m_next_program_index);
        m_next_program_index = -1;
    }

    m_is_running = false;

    // Unload user input.
    m_system.HIDCore().UnloadInputDevices();

    // Enable all controllers
    m_system.HIDCore().SetSupportedStyleTag({Core::HID::NpadStyleSet::All});

    // Shutdown the main emulated process
    if (m_load_result == Core::SystemResultStatus::Success) {
        m_system.DetachDebugger();
        m_system.ShutdownMainProcess();
        m_load_result = Core::SystemResultStatus::ErrorNotInitialized;
        m_window.reset();
        OnEmulationStopped(Core::SystemResultStatus::Success);
        return;
    }

    // Tear down the render window.
    m_window.reset();
}

void EmulationSession::PauseEmulation() {
    std::scoped_lock lock(m_mutex);
    m_system.Pause();
    m_is_paused = true;
}

void EmulationSession::UnPauseEmulation() {
    std::scoped_lock lock(m_mutex);
    m_system.Run();
    m_is_paused = false;
}

void EmulationSession::HaltEmulation() {
    std::scoped_lock lock(m_mutex);
    m_is_running = false;
    m_cv.notify_one();
}

void EmulationSession::RunEmulation() {
    {
        std::scoped_lock lock(m_mutex);
        m_is_running = true;
    }

    // Load the disk shader cache.
    if (Settings::values.use_disk_shader_cache.GetValue()) {
        LoadDiskCacheProgress(VideoCore::LoadCallbackStage::Prepare, 0, 0);
        m_system.Renderer().ReadRasterizer()->LoadDiskResources(
            m_system.GetApplicationProcessProgramID(), std::stop_token{}, LoadDiskCacheProgress);
        LoadDiskCacheProgress(VideoCore::LoadCallbackStage::Complete, 0, 0);
    }

    // Arm playback before the first presented frame, matching the desktop TAS clock.
    // Opt in with `adb shell setprop debug.suyu.tas playback` before launching a title.
    char tas_mode[PROP_VALUE_MAX]{};
    __system_property_get("debug.suyu.tas", tas_mode);
    const bool tas_playback_requested = std::string_view{tas_mode} == "playback";
    auto* const tas = m_input_subsystem.GetTas();
    tas->BeginBootSession(tas_playback_requested ? InputCommon::TasInput::TasBootMode::Playback
                                               : InputCommon::TasInput::TasBootMode::None);
    if (tas_playback_requested) {
        if (Settings::values.tas_enable.GetValue()) {
            const auto [state, frame, lengths] = tas->GetStatus();
            LOG_INFO(Frontend, "Android boot TAS playback armed: player 1 has {} frames",
                     lengths[0]);
        } else {
            LOG_WARNING(Frontend, "Android boot TAS playback requires tas_enable in Controls");
        }
    }

    void(m_system.Run());

    if (m_system.DebuggerEnabled()) {
        m_system.InitializeDebugger();
    }

    while (true) {
        {
            [[maybe_unused]] std::unique_lock lock(m_mutex);
            if (m_cv.wait_for(lock, std::chrono::milliseconds(800),
                              [&]() { return !m_is_running; })) {
                // Emulation halted.
                break;
            }
        }
    }

    // Reset current applet ID.
    m_applet_id = static_cast<int>(Service::AM::AppletId::Application);
}

Common::Android::SoftwareKeyboard::AndroidKeyboard* EmulationSession::SoftwareKeyboard() {
    return m_software_keyboard;
}

void EmulationSession::LoadDiskCacheProgress(VideoCore::LoadCallbackStage stage, int progress,
                                             int max) {
    FrontendClient::Instance().DiskShaderCacheProgress_loadProgress(
        static_cast<int>(stage), progress, max);
}

void EmulationSession::OnEmulationStarted() {
    FrontendClient::Instance().NativeLibrary_onEmulationStarted();
}

void EmulationSession::OnEmulationStopped(Core::SystemResultStatus result) {
    FrontendClient::Instance().NativeLibrary_onEmulationStopped(static_cast<int>(result));
}

void EmulationSession::ChangeProgram(std::size_t program_index) {
    FrontendClient::Instance().NativeLibrary_onProgramChanged(static_cast<int>(program_index));
}

u64 EmulationSession::GetProgramId(const std::string& program_id) {
    try {
        return std::stoull(program_id);
    } catch (...) {
        return 0;
    }
}

static Core::SystemResultStatus RunEmulation(const std::string& filepath,
                                             const size_t program_index,
                                             const bool frontend_initiated) {
    LOG_INFO(Frontend, "starting");

    if (filepath.empty()) {
        LOG_CRITICAL(Frontend, "failed to load: filepath empty!");
        return Core::SystemResultStatus::ErrorLoader;
    }

    SCOPE_EXIT {
        EmulationSession::GetInstance().ShutdownEmulation();
    };

    jconst result = EmulationSession::GetInstance().InitializeEmulation(filepath, program_index,
                                                                        frontend_initiated);
    if (result != Core::SystemResultStatus::Success) {
        return result;
    }

    EmulationSession::GetInstance().RunEmulation();

    return Core::SystemResultStatus::Success;
}

namespace {

struct CpuPartInfo {
    u32 vendor;
    u32 part;
    const char* name;
};

constexpr CpuPartInfo s_cpu_list[] = {
    // ARM - 0x41
    {0x41, 0xd01, "Cortex-A32"},
    {0x41, 0xd02, "Cortex-A34"},
    {0x41, 0xd04, "Cortex-A35"},
    {0x41, 0xd03, "Cortex-A53"},
    {0x41, 0xd05, "Cortex-A55"},
    {0x41, 0xd46, "Cortex-A510"},
    {0x41, 0xd80, "Cortex-A520"},
    {0x41, 0xd88, "Cortex-A520AE"},
    {0x41, 0xd07, "Cortex-A57"},
    {0x41, 0xd06, "Cortex-A65"},
    {0x41, 0xd43, "Cortex-A65AE"},
    {0x41, 0xd08, "Cortex-A72"},
    {0x41, 0xd09, "Cortex-A73"},
    {0x41, 0xd0a, "Cortex-A75"},
    {0x41, 0xd0b, "Cortex-A76"},
    {0x41, 0xd0e, "Cortex-A76AE"},
    {0x41, 0xd0d, "Cortex-A77"},
    {0x41, 0xd41, "Cortex-A78"},
    {0x41, 0xd42, "Cortex-A78AE"},
    {0x41, 0xd4b, "Cortex-A78C"},
    {0x41, 0xd47, "Cortex-A710"},
    {0x41, 0xd4d, "Cortex-A715"},
    {0x41, 0xd81, "Cortex-A720"},
    {0x41, 0xd89, "Cortex-A720AE"},
    {0x41, 0xd87, "Cortex-A725"},
    {0x41, 0xd44, "Cortex-X1"},
    {0x41, 0xd4c, "Cortex-X1C"},
    {0x41, 0xd48, "Cortex-X2"},
    {0x41, 0xd4e, "Cortex-X3"},
    {0x41, 0xd82, "Cortex-X4"},
    {0x41, 0xd85, "Cortex-X925"},
    {0x41, 0xd4a, "Neoverse E1"},
    {0x41, 0xd0c, "Neoverse N1"},
    {0x41, 0xd49, "Neoverse N2"},
    {0x41, 0xd8e, "Neoverse N3"},
    {0x41, 0xd40, "Neoverse V1"},
    {0x41, 0xd4f, "Neoverse V2"},
    {0x41, 0xd84, "Neoverse V3"},
    {0x41, 0xd83, "Neoverse V3AE"},
    // Qualcomm - 0x51
    {0x51, 0x201, "Kryo"},
    {0x51, 0x205, "Kryo"},
    {0x51, 0x211, "Kryo"},
    {0x51, 0x800, "Kryo 385 Gold"},
    {0x51, 0x801, "Kryo 385 Silver"},
    {0x51, 0x802, "Kryo 485 Gold"},
    {0x51, 0x803, "Kryo 485 Silver"},
    {0x51, 0x804, "Kryo 680 Prime"},
    {0x51, 0x805, "Kryo 680 Gold"},
    {0x51, 0x06f, "Krait"},
    {0x51, 0xc00, "Falkor"},
    {0x51, 0xc01, "Saphira"},
    {0x51, 0x001, "Oryon"},
};

const char* find_cpu_name(u32 vendor, u32 part) {
    for (const auto& cpu : s_cpu_list) {
        if (cpu.vendor == vendor && cpu.part == part) {
            return cpu.name;
        }
    }
    return nullptr;
}

u64 read_midr_sysfs(u32 cpu_id) {
    char path[128];
    std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/regs/identification/midr_el1", cpu_id);

    FILE* f = std::fopen(path, "r");
    if (!f) return 0;

    char value[32];
    if (!std::fgets(value, sizeof(value), f)) {
        std::fclose(f);
        return 0;
    }
    std::fclose(f);

    return std::strtoull(value, nullptr, 16);
}

std::pair<u32, std::string> get_pretty_cpus() {
    std::map<u64, int> core_layout;
    u32 valid_cpus = 0;
    for (u32 i = 0; i < std::thread::hardware_concurrency(); ++i) {
        const auto midr = read_midr_sysfs(i);
        if (midr == 0) break;

        valid_cpus++;
        core_layout[midr]++;
    }

    std::string cpus;

    if (!core_layout.empty()) {
        for (const auto& [midr, count] : core_layout) {
            const auto vendor = (midr >> 24) & 0xff;
            const auto part = (midr >> 4) & 0xfff;

            if (!cpus.empty()) cpus += " + ";
            cpus += fmt::format("{}x {}", count, find_cpu_name(vendor, part));
        }
    }

    return {valid_cpus, cpus};
}

std::string get_arm_cpu_name() {
    std::map<u64, int> core_layout;
    for (u32 i = 0; i < std::thread::hardware_concurrency(); ++i) {
        const auto midr = read_midr_sysfs(i);
        if (midr == 0) break;

        core_layout[midr]++;
    }

    if (!core_layout.empty()) {
        const CpuPartInfo* lowest_part = nullptr;
        u32 lowest_part_id = 0xFFFFFFFF;

        for (const auto& [midr, count] : core_layout) {
            const auto vendor = (midr >> 24) & 0xff;
            const auto part = (midr >> 4) & 0xfff;

            for (const auto& cpu : s_cpu_list) {
                if (cpu.vendor == vendor && cpu.part == part) {
                    if (cpu.part < lowest_part_id) {
                        lowest_part_id = cpu.part;
                        lowest_part = &cpu;
                    }
                    break;
                }
            }
        }

        if (lowest_part) {
            return lowest_part->name;
        }
    }

    FILE* f = std::fopen("/proc/cpuinfo", "r");
    if (!f) return "";

    char buf[512];
    std::string result;

    auto trim = [](std::string& s) {
        const auto start = s.find_first_not_of(" \t\r\n");
        const auto end = s.find_last_not_of(" \t\r\n");
        s = (start == std::string::npos) ? "" : s.substr(start, end - start + 1);
    };

    while (std::fgets(buf, sizeof(buf), f)) {
        std::string line(buf);
        if (line.find("Hardware") == 0) {
            auto pos = line.find(':');
            if (pos != std::string::npos) {
                result = line.substr(pos + 1);
                trim(result);
                break;
            }
        }
    }
    std::fclose(f);

    if (!result.empty()) {
        std::transform(result.begin(), result.end(), result.begin(), ::tolower);
    }

    return result;
}

const char* fallback_cpu_detection() {
    static std::string s_result = []() -> std::string {
        std::string result = get_arm_cpu_name();
        if (result.empty()) {
            return "Cortex-A34";
        }
        return result;
    }();

    return s_result.c_str();
}

constexpr u32 VENDOR_QUALCOMM = 0x5143;
constexpr u32 VENDOR_ARM = 0x13B5;

VkPhysicalDeviceProperties GetVulkanDeviceProperties() {
    Common::DynamicLibrary library;
    if (!library.Open("libvulkan.so")) {
        return {};
    }

    Vulkan::vk::InstanceDispatch dld;
    // TODO: warn the user that Vulkan is unavailable rather than hard crash
    const auto instance = Vulkan::CreateInstance(library, dld, VK_API_VERSION_1_1);
    const auto physical_devices = instance.EnumeratePhysicalDevices();
    if (physical_devices.empty()) {
        return {};
    }

    const Vulkan::vk::PhysicalDevice physical_device(physical_devices[0], dld);
    return physical_device.GetProperties();
}

} // namespace

[[maybe_unused]] static bool CheckKgslPresent() {
    constexpr auto KgslPath{"/dev/kgsl-3d0"};

    return access(KgslPath, F_OK) == 0;
}

[[maybe_unused]] bool SupportsCustomDriver() {
    return android_get_device_api_level() >= 28 && CheckKgslPresent();
}

void Binder::NativeLibrary_setAppDirectory(const std::string& directory) {
    Common::FS::SetAppDirectory(directory);
    return;
}

void Binder::NativeLibrary_installFileToNand(const std::string& filename, int32_t* ret) {
    const auto callback = [](size_t max, size_t progress) {
        bool value = false;
        FrontendClient::Instance().NativeLibrary_updateProgress(max, progress, &value);
        return value;
    };

    *ret = static_cast<int32_t>(
        ContentManager::InstallNSP(EmulationSession::GetInstance().System(),
                                   *EmulationSession::GetInstance().System().GetFilesystem(),
                                   filename, callback));
    return;
}

void Binder::NativeLibrary_doesUpdateMatchProgram(const std::string& programId, const std::string& updatePath, bool* ret) {
    u64 program_id = EmulationSession::GetProgramId(programId);
    std::shared_ptr<FileSys::NSP> nsp = std::make_shared<FileSys::NSP>(
        EmulationSession::GetInstance().System().GetFilesystem()->OpenFile(
            updatePath, FileSys::OpenMode::Read));
    for (const auto& item : nsp->GetNCAs()) {
        for (const auto& nca_details : item.second) {
            if (nca_details.second->GetName().ends_with(".cnmt.nca")) {
                auto update_id = nca_details.second->GetTitleId() & ~0xFFFULL;
                if (update_id == program_id) {
                    *ret = true;
                    return;
                }
            }
        }
    }
    *ret = false;
    return;
}

void Binder::NativeLibrary_initializeGpuDriver(const std::string& hookLibDir, const std::string& customDriverDir, const std::string& customDriverName, const std::string& fileRedirectDir) {
    // Log active Freedreno environment variables
    const char* tu_debug = getenv("TU_DEBUG");
    const char* fd_debug = getenv("FD_MESA_DEBUG");
    const char* ir3_debug = getenv("IR3_SHADER_DEBUG");
    const char* fd_rd_dump = getenv("FD_RD_DUMP");
    const char* tu_breadcrumbs = getenv("TU_BREADCRUMBS");

    if (tu_debug || fd_debug || ir3_debug || fd_rd_dump || tu_breadcrumbs) {
        LOG_INFO(Frontend, "[Freedreno] Initializing GPU driver with configuration:");
        if (tu_debug) LOG_INFO(Frontend, "[Freedreno]   TU_DEBUG={}", tu_debug);
        if (fd_debug) LOG_INFO(Frontend, "[Freedreno]   FD_MESA_DEBUG={}", fd_debug);
        if (ir3_debug) LOG_INFO(Frontend, "[Freedreno]   IR3_SHADER_DEBUG={}", ir3_debug);
        if (fd_rd_dump) LOG_INFO(Frontend, "[Freedreno]   FD_RD_DUMP={}", fd_rd_dump);
        if (tu_breadcrumbs) LOG_INFO(Frontend, "[Freedreno]   TU_BREADCRUMBS={}", tu_breadcrumbs);
    }

    EmulationSession::GetInstance().InitializeGpuDriver(
        hookLibDir,
        customDriverDir,
        customDriverName,
        fileRedirectDir);
    return;
}

void Binder::NativeLibrary_reloadKeys(bool* ret) {
    Core::Crypto::KeyManager::Instance().ReloadKeys();
    *ret = Core::Crypto::KeyManager::Instance().AreKeysLoaded();
    return;
}

void Binder::NativeLibrary_initializeSystem(bool reload) {
    // Initialize the emulated system.
    if (!reload) {
        EmulationSession::GetInstance().System().Initialize();
    }
    EmulationSession::GetInstance().InitializeSystem(reload);
    return;
}

void Binder::NativeLibrary_run(const std::string& path, int32_t programIndex, bool frontendInitiated, int64_t* ret) {
    volatile std::atomic_flag flag;
    flag.test_and_set();
    std::thread thread([=, &flag]() {
        std::string p(path);
        FrontendClient::Instance().NativeLibrary_setCurrentThreadName("NativeEmulation", ret);
        flag.clear(std::memory_order_release);
        const Core::SystemResultStatus result{
                RunEmulation(p, programIndex, frontendInitiated)};
        if (result != Core::SystemResultStatus::Success) {
            FrontendClient::Instance().NativeLibrary_exitEmulationActivity(static_cast<int>(result));
        }
    });
    while (flag.test(std::memory_order_acquire));
    thread.detach();
    return;
}

void Binder::NativeLibrary_surfaceChanged(int32_t width, int32_t height) {
    EmulationSession::GetInstance().SetBackendWindow(width, height);
    EmulationSession::GetInstance().SurfaceChanged();
    return;
}

void Binder::NativeLibrary_surfaceDestroyed() {
    EmulationSession::GetInstance().SetBackendWindow(0, 0);
    EmulationSession::GetInstance().SurfaceChanged();
    return;
}

void Binder::NativeLibrary_getAppletCaptureBuffer(std::vector<uint8_t>* ret) {
    using namespace VideoCore::Capture;

    *ret = std::vector<uint8_t>();
    if (!EmulationSession::GetInstance().IsRunning()) {
        return;
    }

    const auto tiled = EmulationSession::GetInstance().System().GPU().GetAppletCaptureBuffer();
    if (tiled.size() < TiledSize) {
        return;
    }

    std::vector<u8> linear(LinearWidth * LinearHeight * BytesPerPixel);
    Tegra::Texture::UnswizzleTexture(linear, tiled, BytesPerPixel, LinearWidth, LinearHeight,
                                     LinearDepth, BlockHeight, BlockDepth);

    *ret = std::move(linear);
    return;
}

void Binder::NativeLibrary_getAppletCaptureWidth(int32_t* ret) {
    *ret = static_cast<int32_t>(VideoCore::Capture::LinearWidth);
    return;
}

void Binder::NativeLibrary_getAppletCaptureHeight(int32_t* ret) {
    *ret = static_cast<int32_t>(VideoCore::Capture::LinearHeight);
    return;
}

void Binder::NativeLibrary_unpauseEmulation() {
    EmulationSession::GetInstance().UnPauseEmulation();
    return;
}

void Binder::NativeLibrary_pauseEmulation() {
    EmulationSession::GetInstance().PauseEmulation();
    return;
}

void Binder::NativeLibrary_stopEmulation() {
    EmulationSession::GetInstance().HaltEmulation();
    return;
}

void Binder::NativeLibrary_isRunning(bool* ret) {
    *ret = EmulationSession::GetInstance().IsRunning();
    return;
}

void Binder::NativeLibrary_isPaused(bool* ret) {
    *ret = EmulationSession::GetInstance().IsPaused();
    return;
}

void Binder::NativeLibrary_getPerfStats(std::vector<double>* ret) {
    *ret = std::vector<double>(4);

    if (EmulationSession::GetInstance().IsRunning()) {
        jconst results = EmulationSession::GetInstance().PerfStats();

        // Converting the structure into an array makes it easier to pass it to the frontend
        (*ret)[0] = results.system_fps;
        (*ret)[1] = results.average_game_fps;
        (*ret)[2] = results.frametime;
        (*ret)[3] = results.emulation_speed;
    }
    return;
}

void Binder::NativeLibrary_getShadersBuilding(int32_t* ret) {
    *ret = 0;

    if (EmulationSession::GetInstance().IsRunning()) {
        *ret = EmulationSession::GetInstance().ShadersBuilding();
    }
    return;
}

void Binder::NativeLibrary_getCpuBackend(std::string* ret) {
    if (Settings::IsNceEnabled()) {
        *ret = "NCE";
    } else {
        *ret = "JIT";
    }
    return;
}

void Binder::NativeLibrary_getGpuDriver(std::string* ret) {
    *ret = EmulationSession::GetInstance().System().GPU().Renderer().GetDeviceVendor();
    return;
}

void Binder::NativeLibrary_getVulkanDriverVersion(std::string* ret) {
    try {
        const auto props = GetVulkanDeviceProperties();
        if (props.deviceID == 0) {
            *ret = "N/A";
            return;
        }

        const u32 driver_version = props.driverVersion;
        const u32 vendor_id = props.vendorID;

        if (driver_version == 0) {
            *ret = "N/A";
            return;
        }

        std::string version_str;

        if (vendor_id == VENDOR_QUALCOMM) {
            const u32 major = (driver_version >> 24) << 2;
            const u32 minor = (driver_version >> 12) & 0xFFF;
            const u32 patch = driver_version & 0xFFF;
            version_str = fmt::format("{}.{}.{}", major, minor, patch);
        }
        else if (vendor_id == VENDOR_ARM) {
            u32 major = VK_API_VERSION_MAJOR(driver_version);
            u32 minor = VK_API_VERSION_MINOR(driver_version);
            u32 patch = VK_API_VERSION_PATCH(driver_version);

            // ARM custom encoding for newer drivers
            if (major > 10) {
                major = (driver_version >> 22) & 0x3FF;
                minor = (driver_version >> 12) & 0x3FF;
                patch = driver_version & 0xFFF;
            }
            version_str = fmt::format("{}.{}.{}", major, minor, patch);
        }
        // Standard Vulkan version encoding for other vendors
        else {
            const u32 major = VK_API_VERSION_MAJOR(driver_version);
            const u32 minor = VK_API_VERSION_MINOR(driver_version);
            const u32 patch = VK_API_VERSION_PATCH(driver_version);
            version_str = fmt::format("{}.{}.{}", major, minor, patch);
        }

        *ret = version_str;
    } catch (...) {
        *ret = "N/A";
    }
    return;
}

void Binder::NativeLibrary_getVulkanApiVersion(std::string* ret) {
    try {
        const auto props = GetVulkanDeviceProperties();
        if (props.deviceID == 0) {
            *ret = "N/A";
            return;
        }

        const u32 api_version = props.apiVersion;
        const u32 major = VK_API_VERSION_MAJOR(api_version);
        const u32 minor = VK_API_VERSION_MINOR(api_version);
        const u32 patch = VK_API_VERSION_PATCH(api_version);
        const u32 variant = VK_API_VERSION_VARIANT(api_version);

        // Include variant if non-zero (rare on Android)
        *ret = variant > 0
            ? fmt::format("{}.{}.{}.{}", variant, major, minor, patch)
            : fmt::format("{}.{}.{}", major, minor, patch);
    } catch (...) {
        *ret = "N/A";
    }
    return;
}

void Binder::NativeLibrary_getGpuModel(std::string* ret) {
    const auto props = GetVulkanDeviceProperties();
    if (props.deviceID == 0) {
        *ret = "Unknown";
        return;
    }

    *ret = props.deviceName;
    return;
}

void Binder::NativeLibrary_getCpuSummary(std::string* ret) {
    get_arm_cpu_name();
    constexpr const char* CPUINFO_PATH = "/proc/cpuinfo";

    auto trim = [](std::string& s) {
        const auto start = s.find_first_not_of(" \t\r\n");
        const auto end = s.find_last_not_of(" \t\r\n");
        s = (start == std::string::npos) ? "" : s.substr(start, end - start + 1);
    };

    auto to_lower = [](std::string s) {
        for (auto& c : s) c = std::tolower(c);
        return s;
    };

    try {
        std::string result;
        std::pair<u32, std::string> pretty_cpus = get_pretty_cpus();
        u32 threads = pretty_cpus.first;
        std::string cpus = pretty_cpus.second;

        fmt::format_to(std::back_inserter(result), "CPUs: {}\n{} Threads",
                       cpus, threads);

        FILE* f = std::fopen(CPUINFO_PATH, "r");
        if (!f) {
            *ret = result;
            return;
        }

        char buf[512];

        if (f) {
            std::set<std::string> feature_set;
            while (std::fgets(buf, sizeof(buf), f)) {
                std::string line(buf);
                if (line.find("Features") == 0 || line.find("features") == 0) {
                    auto pos = line.find(':');
                    if (pos != std::string::npos) {
                        std::string feat_line = line.substr(pos + 1);
                        trim(feat_line);

                        std::istringstream iss(feat_line);
                        std::string feature;
                        while (iss >> feature) {
                            feature_set.insert(to_lower(feature));
                        }
                    }
                }
            }
            std::fclose(f);

            bool has_neon = feature_set.count("neon") || feature_set.count("asimd");
            bool has_fp = feature_set.count("fp") || feature_set.count("vfp");
            bool has_sve = feature_set.count("sve");
            bool has_sve2 = feature_set.count("sve2");
            bool has_crypto = feature_set.count("aes") || feature_set.count("sha1") ||
                             feature_set.count("sha2") || feature_set.count("pmull");
            bool has_dotprod = feature_set.count("asimddp") || feature_set.count("dotprod");
            bool has_i8mm = feature_set.count("i8mm");
            bool has_bf16 = feature_set.count("bf16");
            bool has_atomics = feature_set.count("atomics") || feature_set.count("lse");

            std::string features;
            if (has_neon || has_fp) {
                features += "NEON";
                if (has_dotprod) features += "+DP";
                if (has_i8mm) features += "+I8MM";
                if (has_bf16) features += "+BF16";
            }

            if (has_sve) {
                if (!features.empty()) features += " | ";
                features += "SVE";
                if (has_sve2) features += "2";
            }

            if (has_crypto) {
                if (!features.empty()) features += " | ";
                features += "Crypto";
            }

            if (has_atomics) {
                if (!features.empty()) features += " | ";
                features += "LSE";
            }

            if (!features.empty()) {
                result += "\nFeatures: " + features;
            }
        }

        fmt::format_to(std::back_inserter(result), "\nLLVM CPU: {}", fallback_cpu_detection());

        *ret = result;
    } catch (...) {
        *ret = "Unknown";
    }
    return;
}

void Binder::NativeLibrary_applySettings() {
    EmulationSession::GetInstance().System().ApplySettings();
    EmulationSession::GetInstance().System().HIDCore().ReloadInputDevices();
    return;
}

void Binder::NativeLibrary_logSettings() {
    Settings::LogSettings();
    return;
}

void Binder::NativeLibrary_getDebugKnobAt(int32_t index, bool* ret) {
    *ret = Settings::getDebugKnobAt(static_cast<u8>(index));
    return;
}

void Binder::NativeLibrary_setTurboSpeedLimit(bool enabled) {
    if (enabled) {
        Settings::values.use_speed_limit.SetValue(true);
        Settings::SetSpeedMode(Settings::SpeedMode::Turbo);
    } else {
        Settings::SetSpeedMode(Settings::SpeedMode::Standard);
    }
    return;
}

void Binder::NativeLibrary_setSlowSpeedLimit(bool enabled) {
    if (enabled) {
        Settings::values.use_speed_limit.SetValue(true);
        Settings::SetSpeedMode(Settings::SpeedMode::Slow);
    } else {
        Settings::SetSpeedMode(Settings::SpeedMode::Standard);
    }
    return;
}

void Binder::NativeLibrary_setStandardSpeedLimit(bool enabled) {
    Settings::values.use_speed_limit.SetValue(enabled);
    if (enabled) {
        Settings::SetSpeedMode(Settings::SpeedMode::Standard);
    }
    return;
}

void Binder::NativeLibrary_isTurboMode(bool* ret) {
    *ret = Settings::values.current_speed_mode.GetValue() == Settings::SpeedMode::Turbo;
    return;
}

void Binder::NativeLibrary_isSlowMode(bool* ret) {
    *ret = Settings::values.current_speed_mode.GetValue() == Settings::SpeedMode::Slow;
    return;
}

void Binder::NativeLibrary_checkForUpdate(std::vector<std::string>* ret) {
    *ret = std::vector<std::string>();
#ifdef ENABLE_UPDATE_CHECKER
    std::optional<Common::Net::Release> release = UpdateChecker::GetUpdate();
    if (!release) {
        return;
    }

    LOG_DEBUG(Frontend, "Tag: {}", release->tag);
    LOG_DEBUG(Frontend, "Title: {}", release->title);
    LOG_DEBUG(Frontend, "Body: {}", release->body);
    LOG_DEBUG(Frontend, "Url: {}", release->html_url);

    ret->push_back(release->tag);
    ret->push_back(release->title);
    ret->push_back(release->body);
    ret->push_back(release->html_url);

    // Android *should* only ever define a single asset.
    // If not, something has gone wrong, but the Kotlin side can handle it.
    const auto assets = release->GetPlatformAssets();
    for (const Common::Net::Asset& a : assets) {
        ret->push_back(a.path);
    }
#endif
    return;
}

void Binder::NativeLibrary_isUpdateCheckerEnabled(bool* ret) {
#ifdef ENABLE_UPDATE_CHECKER
    *ret = true;
#else
    *ret = false;
#endif
    return;
}

void Binder::NativeLibrary_isNightlyBuild(bool* ret) {
#ifdef NIGHTLY_BUILD
    *ret = true;
#else
    *ret = false;
#endif
    return;
}

void Binder::NativeLibrary_getBuildVersion(std::string* ret) {
    *ret = Common::g_build_version;
    return;
}

void Binder::NativeLibrary_logDeviceInfo() {
    LOG_INFO(Frontend, "suyu Version: {}-{}", Common::g_scm_branch, Common::g_scm_desc);
    LOG_INFO(Frontend, "Host OS: Android API level {}", android_get_device_api_level());
    return;
}

void Binder::NativeLibrary_submitInlineKeyboardText(const std::string& text) {
    const std::u16string input = Common::UTF8ToUTF16(text);
    EmulationSession::GetInstance().SoftwareKeyboard()->SubmitInlineKeyboardText(input);
    return;
}

void Binder::NativeLibrary_submitInlineKeyboardInput(int32_t key_code) {
    EmulationSession::GetInstance().SoftwareKeyboard()->SubmitInlineKeyboardInput(key_code);
    return;
}

void Binder::NativeLibrary_initializeEmptyUserDirectory() {
    const auto nand_dir = Common::FS::GetSuyuPath(Common::FS::SuyuPath::NANDDir);
    auto vfs_nand_dir = EmulationSession::GetInstance().System().GetFilesystem()->OpenDirectory(
        Common::FS::PathToUTF8String(nand_dir), FileSys::OpenMode::Read);

    const auto user_id = EmulationSession::GetInstance().System().GetProfileManager().GetUser(
        static_cast<std::size_t>(0));
    ASSERT(user_id);

    const auto user_save_data_path = FileSys::SaveDataFactory::GetFullPath(
        {}, vfs_nand_dir, FileSys::SaveDataSpaceId::User, FileSys::SaveDataType::Account, 1,
        user_id->AsU128(), 0);

    const auto full_path = Common::FS::ConcatPathSafe(nand_dir, user_save_data_path);
    if (!Common::FS::CreateParentDirs(full_path)) {
        LOG_WARNING(Frontend, "Failed to create full path of the default user's save directory");
    }
    return;
}

void Binder::NativeLibrary_playTimeManagerInit() {
    // for some reason the full user directory isnt initialized in Android, so we need to create it
    const auto play_time_dir = Common::FS::GetSuyuPath(Common::FS::SuyuPath::PlayTimeDir);
    if (!Common::FS::IsDir(play_time_dir) && !Common::FS::CreateDir(play_time_dir)) {
        LOG_WARNING(Frontend, "Failed to create play time directory");
    }

    play_time_manager = std::make_unique<PlayTime::PlayTimeManager>();
    return;
}

void Binder::NativeLibrary_playTimeManagerStart() {
    if (play_time_manager) {
        play_time_manager->SetProgramId(EmulationSession::GetInstance().System().GetApplicationProcessProgramID());
        play_time_manager->Start();
    }
    return;
}

void Binder::NativeLibrary_playTimeManagerStop() {
    if (play_time_manager) {
        play_time_manager->Stop();
    }
    return;
}

void Binder::NativeLibrary_playTimeManagerGetPlayTime(const std::string& programId, int64_t* ret) {
    *ret = 0;
    if (play_time_manager) {
        u64 program_id = EmulationSession::GetProgramId(programId);
        *ret = static_cast<int64_t>(play_time_manager->GetPlayTime(program_id));
    }
    return;
}

void Binder::NativeLibrary_playTimeManagerGetCurrentTitleId(int64_t* ret) {
    *ret = static_cast<int64_t>(
        EmulationSession::GetInstance().System().GetApplicationProcessProgramID());
    return;
}

void Binder::NativeLibrary_playTimeManagerResetProgramPlayTime(const std::string& programId) {
    if (play_time_manager) {
        u64 program_id = EmulationSession::GetProgramId(programId);
        play_time_manager->ResetProgramPlayTime(program_id);
    }
    return;
}

void Binder::NativeLibrary_playTimeManagerSetPlayTime(const std::string& programId, int64_t playTimeSeconds) {
    if (play_time_manager) {
        u64 program_id = EmulationSession::GetProgramId(programId);
        play_time_manager->SetPlayTime(program_id, static_cast<u64>(playTimeSeconds));
    }
    return;
}

void Binder::NativeLibrary_getAppletLaunchPath(int64_t id, std::string* ret) {
    auto bis_system =
        EmulationSession::GetInstance().System().GetFileSystemController().GetSystemNANDContents();
    if (!bis_system) {
        *ret = "";
        return;
    }

    auto applet_nca =
        bis_system->GetEntry(static_cast<u64>(id), FileSys::ContentRecordType::Program);
    if (!applet_nca) {
        *ret = "";
        return;
    }

    *ret = applet_nca->GetFullPath();
    return;
}

void Binder::NativeLibrary_setCurrentAppletId(int32_t appletId) {
    EmulationSession::GetInstance().SetAppletId(appletId);
    return;
}

void Binder::NativeLibrary_setCabinetMode(int32_t cabinetMode) {
    EmulationSession::GetInstance().System().GetFrontendAppletHolder().SetCabinetMode(
        static_cast<Service::NFP::CabinetMode>(cabinetMode));
    return;
}

static bool isFirmwarePresent() {
    return FirmwareManager::CheckFirmwarePresence(EmulationSession::GetInstance().System());
}

void Binder::NativeLibrary_isFirmwareAvailable(bool* ret) {
    *ret = isFirmwarePresent();
    return;
}

void Binder::NativeLibrary_firmwareVersion(std::string* ret) {
    const auto pair = FirmwareManager::GetFirmwareVersion(EmulationSession::GetInstance().System());
    const auto firmware_data = pair.first;
    const auto result = pair.second;

    if (result.IsError() || !isFirmwarePresent()) {
        *ret = "N/A";
        return;
    }

    const std::string display_version(firmware_data.display_version.data());
    const std::string display_title(firmware_data.display_title.data());

    LOG_INFO(Frontend, "Installed firmware: {}", display_title);

    *ret = display_version;
    return;
}

void Binder::NativeLibrary_gameRequiresFirmware(const std::string& programId, bool* ret) {
    auto program_id = EmulationSession::GetProgramId(programId);

    *ret = FirmwareManager::GameRequiresFirmware(program_id);
    return;
}

void Binder::NativeLibrary_installKeys(const std::string& path, const std::string& ext, int32_t* ret) {
    *ret = static_cast<int32_t>(FirmwareManager::InstallKeys(path, ext));
    return;
}

void Binder::NativeLibrary_getPatchesForFile(const std::string& path, const std::string& programId, std::vector<IBackendPatch>* ret) {
    *ret = std::vector<IBackendPatch>();
    const auto vFile =
        Core::GetGameFileFromPath(EmulationSession::GetInstance().System().GetFilesystem(), path);
    if (vFile == nullptr) {
        return;
    }

    auto& system = EmulationSession::GetInstance().System();
    auto program_id = EmulationSession::GetProgramId(programId);
    const FileSys::PatchManager pm{program_id, system.GetFileSystemController(),
                                   system.GetContentProvider()};
    const auto loader = Loader::GetLoader(system, vFile);

    FileSys::VirtualFile update_raw;
    loader->ReadUpdateRaw(update_raw);

    const auto patches = pm.GetPatches(update_raw);
    ret->reserve(patches.size());
    for (const auto& patch : patches) {
        IBackendPatch out;
        out.enabled = patch.enabled;
        out.name = patch.name;
        out.version = patch.version;
        out.type = static_cast<int32_t>(patch.type);
        out.program_id = static_cast<int64_t>(patch.program_id);
        out.title_id = static_cast<int64_t>(patch.title_id);
        out.numeric_version = static_cast<int64_t>(patch.numeric_version);
        out.source = static_cast<int32_t>(patch.source);
        ret->push_back(std::move(out));
    }
    return;
}

void Binder::NativeLibrary_removeUpdate(const std::string& programId) {
    auto program_id = EmulationSession::GetProgramId(programId);
    ContentManager::RemoveUpdate(EmulationSession::GetInstance().System().GetFileSystemController(),
                                 program_id);
    return;
}

void Binder::NativeLibrary_removeDLC(const std::string& programId) {
    auto program_id = EmulationSession::GetProgramId(programId);
    ContentManager::RemoveAllDLC(EmulationSession::GetInstance().System(), program_id);
    return;
}

void Binder::NativeLibrary_removeMod(const std::string& programId, const std::string& name) {
    auto program_id = EmulationSession::GetProgramId(programId);
    ContentManager::RemoveMod(EmulationSession::GetInstance().System().GetFileSystemController(),
                              program_id, name);
    return;
}

void Binder::NativeLibrary_verifyInstalledContents(std::vector<std::string>* ret) {
    const auto callback = [](size_t max, size_t progress) {
        bool value = false;
        FrontendClient::Instance().NativeLibrary_updateProgress(max, progress, &value);
        return value;
    };

    auto& session = EmulationSession::GetInstance();
    *ret = ContentManager::VerifyInstalledContents(
        session.System(), *session.GetContentProvider(), callback);
    return;
}

void Binder::NativeLibrary_verifyGameContents(const std::string& path, int32_t* ret) {
    const auto callback = [](size_t max, size_t progress) {
        bool value = false;
        FrontendClient::Instance().NativeLibrary_updateProgress(max, progress, &value);
        return value;
    };
    auto& session = EmulationSession::GetInstance();
    *ret = static_cast<int32_t>(ContentManager::VerifyGameContents(
        session.System(), path, callback));
    return;
}

void Binder::NativeLibrary_getSavePath(const std::string& programId, std::string* ret) {
    auto program_id = EmulationSession::GetProgramId(programId);
    if (program_id == 0) {
        *ret = "";
        return;
    }

    auto& system = EmulationSession::GetInstance().System();

    Service::Account::ProfileManager manager;
    // TODO: Pass in a selected user once we get the relevant UI working
    const auto user_id = manager.GetUser(static_cast<std::size_t>(0));
    ASSERT(user_id);

    const auto saveDir = Common::FS::GetSuyuPath(Common::FS::SuyuPath::SaveDir);
    auto vfsSaveDir = system.GetFilesystem()->OpenDirectory(Common::FS::PathToUTF8String(saveDir),
                                                            FileSys::OpenMode::Read);

    *ret = FileSys::SaveDataFactory::GetFullPath(
        {}, vfsSaveDir, FileSys::SaveDataSpaceId::User, FileSys::SaveDataType::Account, program_id,
        user_id->AsU128(), 0);
    return;
}

void Binder::NativeLibrary_getDefaultProfileSaveDataRoot(bool future, std::string* ret) {
    Service::Account::ProfileManager manager;
    // TODO: Pass in a selected user once we get the relevant UI working
    const auto user_id = manager.GetUser(static_cast<std::size_t>(0));
    ASSERT(user_id);

    *ret = FileSys::SaveDataFactory::GetUserGameSaveDataRoot(user_id->AsU128(), future);
    return;
}

void Binder::NativeLibrary_addFileToFilesystemProvider(const std::string& path) {
    EmulationSession::GetInstance().ConfigureFilesystemProvider(path);
    return;
}

void Binder::NativeLibrary_addGameFolderFileToFilesystemProvider(const std::string& path) {
    EmulationSession::GetInstance().ConfigureFilesystemProviderFromGameFolder(path);
    return;
}

void Binder::NativeLibrary_clearFilesystemProvider() {
    EmulationSession::GetInstance().GetContentProvider()->ClearAllEntries();
    return;
}

void Binder::NativeLibrary_getVirtualAmiiboState(int32_t* ret) {
    if (!EmulationSession::GetInstance().IsRunning()) {
        *ret = static_cast<int32_t>(InputCommon::VirtualAmiibo::State::Disabled);
        return;
    }

    auto* virtual_amiibo =
        EmulationSession::GetInstance().GetInputSubsystem().GetVirtualAmiibo();
    if (virtual_amiibo == nullptr) {
        *ret = static_cast<int32_t>(InputCommon::VirtualAmiibo::State::Disabled);
        return;
    }

    *ret = static_cast<int32_t>(virtual_amiibo->GetCurrentState());
    return;
}

void Binder::NativeLibrary_loadAmiibo(const std::vector<uint8_t>& data, int32_t* ret) {
    if (!EmulationSession::GetInstance().IsRunning()) {
        *ret = static_cast<int32_t>(InputCommon::VirtualAmiibo::Info::WrongDeviceState);
        return;
    }

    auto* virtual_amiibo =
        EmulationSession::GetInstance().GetInputSubsystem().GetVirtualAmiibo();
    if (virtual_amiibo == nullptr) {
        *ret = static_cast<int32_t>(InputCommon::VirtualAmiibo::Info::Unknown);
        return;
    }

    std::vector<u8> bytes(data.begin(), data.end());
    const auto info =
        virtual_amiibo->LoadAmiibo(std::span<u8>(bytes.data(), bytes.size()));
    *ret = static_cast<int32_t>(info);
    return;
}

void Binder::NativeLibrary_areKeysPresent(bool* ret) {
    auto& system = EmulationSession::GetInstance().System();
    system.GetFileSystemController().CreateFactories(*system.GetFilesystem());
    *ret = ContentManager::AreKeysPresent();
    return;
}

void Binder::NativeLibrary_updatePowerState(int32_t percentage, bool isCharging, bool hasBattery) {
    g_battery_percentage.store(percentage, std::memory_order_relaxed);
    g_is_charging.store(isCharging, std::memory_order_relaxed);
    g_has_battery.store(hasBattery, std::memory_order_relaxed);
    return;
}

void Binder::NativeLibrary_initMultiplayer() {
    if (multiplayer) {
        return;
    }

    announce_multiplayer_session = std::make_shared<Core::AnnounceMultiplayerSession>();

    multiplayer = std::make_unique<AndroidMultiplayer>(s_instance.System(), announce_multiplayer_session);
    multiplayer->NetworkInit();
    return;
}

void Binder::NativeLibrary_getAllUsers(std::vector<std::string>* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();

    manager.ResetUserSaveFile();

    if (manager.GetUserCount() == 0) {
        manager.CreateNewUser(Common::UUID::MakeRandom(), "suyu");
        manager.WriteUserSaveFile();
    }

    const auto& users = manager.GetAllUsers();

    *ret = std::vector<std::string>();
    for (const auto& user : users) {
        if (user.IsValid()) {
            ret->push_back(user.FormattedString());
        }
    }
    return;
}

void Binder::NativeLibrary_getUserUsername(const std::string& uuid, std::string* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    const auto user_uuid = Common::UUID{uuid};

    Service::Account::ProfileBase profile{};
    if (!manager.GetProfileBase(user_uuid, profile)) {
        *ret = "";
        return;
    }

    *ret = Common::StringFromFixedZeroTerminatedBuffer(
        reinterpret_cast<const char*>(profile.username.data()), profile.username.size());
    return;
}

void Binder::NativeLibrary_getUserCount(int64_t* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    *ret = static_cast<int64_t>(manager.GetUserCount());
    return;
}

void Binder::NativeLibrary_canCreateUser(bool* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    *ret = manager.CanSystemRegisterUser();
    return;
}

void Binder::NativeLibrary_createUser(const std::string& uuid, const std::string& username, bool* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    const auto user_uuid = Common::UUID{uuid};

    const auto result = manager.CreateNewUser(user_uuid, username);
    if (result.IsSuccess()) {
        manager.WriteUserSaveFile();
        *ret = true;
        return;
    }
    *ret = false;
    return;
}

void Binder::NativeLibrary_updateUserUsername(const std::string& uuid, const std::string& username, bool* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    const auto user_uuid = Common::UUID{uuid};

    Service::Account::ProfileBase profile{};
    if (!manager.GetProfileBase(user_uuid, profile)) {
        *ret = false;
        return;
    }

    std::fill(profile.username.begin(), profile.username.end(), '\0');
    std::copy(username.begin(), username.end(), profile.username.begin());

    if (manager.SetProfileBase(user_uuid, profile)) {
        manager.WriteUserSaveFile();
        *ret = true;
        return;
    }
    *ret = false;
    return;
}

void Binder::NativeLibrary_removeUser(const std::string& uuid, bool* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    const auto user_uuid = Common::UUID{uuid};

    const auto user_index = manager.GetUserIndex(user_uuid);
    if (!user_index) {
        *ret = false;
        return;
    }

    if (Settings::values.current_user.GetValue() == static_cast<s32>(*user_index)) {
        Settings::values.current_user = 0;
    }

    if (manager.RemoveUser(user_uuid)) {
        manager.WriteUserSaveFile();
        manager.ResetUserSaveFile();
        *ret = true;
        return;
    }
    *ret = false;
    return;
}

void Binder::NativeLibrary_getCurrentUser(std::string* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    const auto user_id = manager.GetUser(Settings::values.current_user.GetValue());
    if (!user_id) {
        *ret = "";
        return;
    }
    *ret = user_id->FormattedString();
    return;
}

void Binder::NativeLibrary_setCurrentUser(const std::string& uuid, bool* ret) {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    const auto user_uuid = Common::UUID{uuid};

    const auto index = manager.GetUserIndex(user_uuid);
    if (index) {
        Settings::values.current_user = static_cast<s32>(*index);
        *ret = true;
        return;
    }
    *ret = false;
    return;
}

void Binder::NativeLibrary_getUserImagePath(const std::string& uuid, std::string* ret) {
    const auto user_uuid = Common::UUID{uuid};

    const auto path = Common::FS::GetSuyuPath(Common::FS::SuyuPath::NANDDir) /
        fmt::format("system/save/8000000000000010/su/avators/{}.jpg", user_uuid.FormattedString());

    *ret = Common::FS::PathToUTF8String(path);
    return;
}

void Binder::NativeLibrary_saveUserImage(const std::string& uuid, const std::string& imagePath, bool* ret) {
    const auto user_uuid = Common::UUID{uuid};

    const auto dest_path = Common::FS::GetSuyuPath(Common::FS::SuyuPath::NANDDir) /
        fmt::format("system/save/8000000000000010/su/avators/{}.jpg", user_uuid.FormattedString());

    const auto dest_dir = dest_path.parent_path();
    if (!Common::FS::CreateDirs(dest_dir)) {
        *ret = false;
        return;
    }

    try {
        std::filesystem::copy_file(imagePath, dest_path,
            std::filesystem::copy_options::overwrite_existing);
        *ret = true;
    } catch (const std::filesystem::filesystem_error& e) {
        LOG_ERROR(Common_Filesystem, "Failed to copy image file: {}", e.what());
        *ret = false;
    }
    return;
}

void Binder::NativeLibrary_reloadProfiles() {
    auto& manager = EmulationSession::GetInstance().System().GetProfileManager();
    manager.ResetUserSaveFile();

    // create a default user if non exist
    if (manager.GetUserCount() == 0) {
        manager.CreateNewUser(Common::UUID::MakeRandom(), "suyu");
        manager.WriteUserSaveFile();
    }

    LOG_INFO(Service_ACC, "Profile manager reloaded, user count: {}", manager.GetUserCount());
    return;
}

// for firmware avatar images
static std::vector<uint8_t> DecompressYaz0(const FileSys::VirtualFile& file) {
    if (!file) {
        return std::vector<uint8_t>();
    }

    uint32_t magic{};
    file->ReadObject(&magic, 0);
    if (magic != Common::MakeMagic('Y', 'a', 'z', '0')) {
        return std::vector<uint8_t>();
    }

    uint32_t decoded_length{};
    file->ReadObject(&decoded_length, 4);
    decoded_length = Common::swap32(decoded_length);

    std::size_t input_size = file->GetSize() - 16;
    std::vector<uint8_t> input(input_size);
    file->ReadBytes(input.data(), input_size, 16);

    uint32_t input_offset{};
    uint32_t output_offset{};
    std::vector<uint8_t> output(decoded_length);

    uint16_t mask{};
    uint8_t header{};

    while (output_offset < decoded_length) {
        if ((mask >>= 1) == 0) {
            if (input_offset >= input.size()) break;
            header = input[input_offset++];
            mask = 0x80;
        }

        if ((header & mask) != 0) {
            if (output_offset >= output.size() || input_offset >= input.size()) {
                break;
            }
            output[output_offset++] = input[input_offset++];
        } else {
            if (input_offset + 1 >= input.size()) break;
            uint8_t byte1 = input[input_offset++];
            uint8_t byte2 = input[input_offset++];

            uint32_t dist = ((byte1 & 0xF) << 8) | byte2;
            uint32_t position = output_offset - (dist + 1);

            uint32_t length = byte1 >> 4;
            if (length == 0) {
                if (input_offset >= input.size()) break;
                length = static_cast<uint32_t>(input[input_offset++]) + 0x12;
            } else {
                length += 2;
            }

            for (uint32_t i = 0; i < length && output_offset < decoded_length; ++i) {
                output[output_offset++] = output[position++];
            }
        }
    }

    return output;
}

static FileSys::VirtualDir GetFirmwareAvatarDirectory() {
    constexpr u64 AvatarImageDataId = 0x010000000000080AULL;

    auto* bis_system = EmulationSession::GetInstance().System().GetFileSystemController().GetSystemNANDContents();
    if (!bis_system) {
        return nullptr;
    }

    const auto nca = bis_system->GetEntry(AvatarImageDataId, FileSys::ContentRecordType::Data);
    if (!nca) {
        return nullptr;
    }

    const auto romfs = nca->GetRomFS();
    if (!romfs) {
        return nullptr;
    }

    const auto extracted = FileSys::ExtractRomFS(romfs);
    if (!extracted) {
        return nullptr;
    }

    return extracted->GetSubdirectory("chara");
}

void Binder::NativeLibrary_getFirmwareAvatarCount(int32_t* ret) {
    const auto chara_dir = GetFirmwareAvatarDirectory();
    if (!chara_dir) {
        *ret = 0;
        return;
    }

    int count = 0;
    for (const auto& item : chara_dir->GetFiles()) {
        if (item->GetExtension() == "szs") {
            count++;
        }
    }
    *ret = count;
    return;
}

void Binder::NativeLibrary_getFirmwareAvatarImage(int32_t index, std::vector<uint8_t>* ret) {
    *ret = std::vector<uint8_t>();
    const auto chara_dir = GetFirmwareAvatarDirectory();
    if (!chara_dir) {
        return;
    }

    int current_index = 0;
    for (const auto& item : chara_dir->GetFiles()) {
        if (item->GetExtension() != "szs") {
            continue;
        }

        if (current_index == index) {
            *ret = DecompressYaz0(item);
            return;
        }
        current_index++;
    }
    return;
}

void Binder::NativeLibrary_getDefaultAccountBackupJpeg(std::vector<uint8_t>* ret) {
    *ret = std::vector<uint8_t>(Core::Constants::ACCOUNT_BACKUP_JPEG.begin(),
                                         Core::Constants::ACCOUNT_BACKUP_JPEG.end());
    return;
}

void Binder::NetPlayManager_netPlayGetPublicRooms(std::vector<std::string>* ret) {
    if (!multiplayer) {
        *ret = std::vector<std::string>();
        return;
    }
    *ret = multiplayer->NetPlayGetPublicRooms();
    return;
}

void Binder::NetPlayManager_netPlayCreateRoom(const std::string& ipaddress, int32_t port, const std::string& username, const std::string& preferredGameName, int64_t preferredGameId, const std::string& password, const std::string& roomName, int32_t maxPlayers, bool isPublic, int32_t* ret) {
    if (!multiplayer) {
        *ret = static_cast<int32_t>(NetPlayStatus::NETWORK_ERROR);
        return;
    }
    *ret = static_cast<int32_t>(
            multiplayer->NetPlayCreateRoom(ipaddress, port, username, preferredGameName,
                              static_cast<u64>(preferredGameId), password,
                              roomName, maxPlayers, isPublic));
    return;
}

void Binder::NetPlayManager_netPlayJoinRoom(const std::string& ipaddress, int32_t port, const std::string& username, const std::string& password, int32_t* ret) {
    if (!multiplayer) {
        *ret = static_cast<int32_t>(NetPlayStatus::NETWORK_ERROR);
        return;
    }
    *ret = static_cast<int32_t>(
            multiplayer->NetPlayJoinRoom(ipaddress, port, username, password));
    return;
}

void Binder::NetPlayManager_netPlayRoomInfo(std::vector<std::string>* ret) {
    if (!multiplayer) {
        *ret = std::vector<std::string>();
        return;
    }
    *ret = multiplayer->NetPlayRoomInfo();
    return;
}

void Binder::NetPlayManager_netPlayIsJoined(bool* ret) {
    *ret = multiplayer && multiplayer->NetPlayIsJoined();
    return;
}

void Binder::NetPlayManager_netPlayIsHostedRoom(bool* ret) {
    *ret = multiplayer && multiplayer->NetPlayIsHostedRoom();
    return;
}

void Binder::NetPlayManager_netPlaySendMessage(const std::string& msg) {
    if (multiplayer) {
        multiplayer->NetPlaySendMessage(msg);
    }
    return;
}

void Binder::NetPlayManager_netPlayKickUser(const std::string& username) {
    if (multiplayer) {
        multiplayer->NetPlayKickUser(username);
    }
    return;
}

void Binder::NetPlayManager_netPlayLeaveRoom() {
    if (multiplayer) {
        multiplayer->NetPlayLeaveRoom();
    }
    return;
}

void Binder::NetPlayManager_netPlayIsModerator(bool* ret) {
    *ret = multiplayer && multiplayer->NetPlayIsModerator();
    return;
}

void Binder::NetPlayManager_netPlayGetBanList(std::vector<std::string>* ret) {
    if (!multiplayer) {
        *ret = std::vector<std::string>();
        return;
    }
    *ret = multiplayer->NetPlayGetBanList();
    return;
}

void Binder::NetPlayManager_netPlayBanUser(const std::string& username) {
    if (multiplayer) {
        multiplayer->NetPlayBanUser(username);
    }
    return;
}

void Binder::NetPlayManager_netPlayUnbanUser(const std::string& username) {
    if (multiplayer) {
        multiplayer->NetPlayUnbanUser(username);
    }
    return;
}

void Binder::GpuDriverHelper_supportsCustomDriverLoading(bool* ret) {
#ifdef ARCHITECTURE_arm64
    // If the KGSL device exists custom drivers can be loaded using adrenotools
    *ret = SupportsCustomDriver();
#else
    *ret = false;
#endif
    return;
}

void Binder::GpuDriverHelper_getSystemDriverInfo(const std::string& hookLibPath, std::vector<std::string>* ret) {
    *ret = std::vector<std::string>(2);
#ifdef ARCHITECTURE_arm64
    AImageReader* image_reader = nullptr;
    ANativeWindow* native_window = nullptr;
    const uint64_t usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER;
    AImageReader_newWithUsage(1, 1, AIMAGE_FORMAT_RGBA_8888, usage, 2, &image_reader);
    AImageReader_getWindow(image_reader, &native_window);
    const char* file_redirect_dir_{};
    int featureFlags{};
    auto handle = adrenotools_open_libvulkan(RTLD_NOW, featureFlags, nullptr, hookLibPath.c_str(),
                                             nullptr, nullptr, file_redirect_dir_, nullptr);
    auto driver_library = std::make_shared<Common::DynamicLibrary>(handle);
    auto window =
        std::make_unique<EmuWindow_Android>(native_window, driver_library);

    Vulkan::vk::InstanceDispatch dld;
    Vulkan::vk::Instance vk_instance = Vulkan::CreateInstance(
        *driver_library, dld, VK_API_VERSION_1_1, Core::Frontend::WindowSystemType::Android);

    auto surface = Vulkan::CreateSurface(vk_instance, window->GetWindowInfo());

    auto device = Vulkan::CreateDevice(vk_instance, dld, *surface);

    auto driver_version = device.GetDriverVersion();
    auto version_string =
        fmt::format("{}.{}.{}", VK_API_VERSION_MAJOR(driver_version),
                    VK_API_VERSION_MINOR(driver_version), VK_API_VERSION_PATCH(driver_version));
    auto driver_name = device.GetDriverName();

    (*ret)[0] = version_string;
    (*ret)[1] = driver_name;

    window.reset();
    AImageReader_delete(image_reader);
#else
    (*ret)[0] = "1.1.0"; // Assume lowest Vulkan level
    (*ret)[1] = "generic";
#endif
    return;
}

void Binder::GpuDriverHelper_getGpuModel(const std::string& hookLibPath, std::string* ret) {
#ifdef ARCHITECTURE_arm64
    AImageReader* image_reader = nullptr;
    ANativeWindow* native_window = nullptr;
    const uint64_t usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER;
    AImageReader_newWithUsage(1, 1, AIMAGE_FORMAT_RGBA_8888, usage, 2, &image_reader);
    AImageReader_getWindow(image_reader, &native_window);
    const char* file_redirect_dir_{};
    int featureFlags{};
    auto handle = adrenotools_open_libvulkan(RTLD_NOW, featureFlags, nullptr, hookLibPath.c_str(),
                                             nullptr, nullptr, file_redirect_dir_, nullptr);
    auto driver_library = std::make_shared<Common::DynamicLibrary>(handle);
    auto window =
        std::make_unique<EmuWindow_Android>(native_window, driver_library);

    Vulkan::vk::InstanceDispatch dld;
    Vulkan::vk::Instance vk_instance = Vulkan::CreateInstance(
        *driver_library, dld, VK_API_VERSION_1_1, Core::Frontend::WindowSystemType::Android);

    auto surface = Vulkan::CreateSurface(vk_instance, window->GetWindowInfo());

    auto device = Vulkan::CreateDevice(vk_instance, dld, *surface);

    *ret = std::string{device.GetModelName()};

    window.reset();
    AImageReader_delete(image_reader);
#else
    *ret = "no-info";
#endif
    return;
}

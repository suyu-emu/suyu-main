// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <string>

// Native (non-protobuf) structs exchanged at the IPC boundary on the C++
// side. The dispatch layer (ipc_converters) translates between these and the
// generated suyu::ipc protobuf messages.
struct NativePatch {
    bool enabled = false;
    std::string name;
    std::string version;
    int32_t type = 0;
    int64_t program_id = 0;
    int64_t title_id = 0;
    int64_t numeric_version = 0;
    int32_t source = 0;
};

struct NativeKeyboardConfig {
    std::string ok_text;
    std::string header_text;
    std::string sub_text;
    std::string guide_text;
    std::string initial_text;
    char16_t left_optional_symbol_key = 0;
    char16_t right_optional_symbol_key = 0;
    int32_t max_text_length = 0;
    int32_t min_text_length = 0;
    int32_t initial_cursor_position = 0;
    int32_t type = 0;
    int32_t password_mode = 0;
    int32_t text_draw_type = 0;
    int32_t key_disable_flags = 0;
    bool use_blur_background = false;
    bool enable_backspace_button = false;
    bool enable_return_button = false;
    bool disable_cancel_button = false;
};

struct NativeKeyboardData {
    std::string text;
    int32_t result = 0;
};

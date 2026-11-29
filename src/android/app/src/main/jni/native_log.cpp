// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <common/logging/log.h>
#include "binder.h"

void Binder::Log_debug(const std::string& message) {
    LOG_DEBUG(Frontend, "{}", message);
    return;
}

void Binder::Log_warning(const std::string& message) {
    LOG_WARNING(Frontend, "{}", message);
    return;
}

void Binder::Log_info(const std::string& message) {
    LOG_INFO(Frontend, "{}", message);
    return;
}

void Binder::Log_error(const std::string& message) {
    LOG_ERROR(Frontend, "{}", message);
    return;
}

void Binder::Log_critical(const std::string& message) {
    LOG_CRITICAL(Frontend, "{}", message);
    return;
}

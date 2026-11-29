// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <string>

#include "android_protocol.h"
#include "backend_dispatch.h"

// Per-thread message socket to the app process. Created lazily on first use
// and registered with the app over fileDescriptorFd; the app answers calls
// on it and may issue nested backend calls in the meantime.
int GetThreadMessageSocket();

// Send one call to the app process and block until its reply arrives.
// Frames with positive method ids received while waiting are nested backend
// calls and are dispatched locally before continuing to wait.
static inline void TransactFrontend(int32_t method, const std::string& request,
                                    std::string* reply) {
    const int fd = GetThreadMessageSocket();
    SendMessage(fd, method, request);
    for (;;) {
        std::string payload;
        const int32_t code = RecvMessage(fd, &payload);
        if (code <= 0) {
            // Reply to this call (negated method) or peer death (0).
            reply->swap(payload);
            return;
        }
        std::string nested_reply;
        DispatchBackendCall(code, payload, &nested_reply);
        SendMessage(fd, -code, nested_reply);
    }
}

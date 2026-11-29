// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <sys/prctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstdint>
#include <string>

#include <android/hardware_buffer.h>

#include "emu_window/backend_window.h"
#include "android_protocol.h"
#include "binder.h"
#include "frontend_client.h"
#include "ipc_transport.h"
#include "common/logging/log.h"
#include "input_common/drivers/android.h"

static int hardwareBufferFd;
static int vibratorFd;

static int socketpair(int fds[2]) {
    return socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
}

static int createFileDescriptor(int sendFd, int(*func)(int*) = &socketpair) {
    int fds[2];
    if (func(fds)) return -1;
    sendFileDescriptor(sendFd, fds[0]);
    close(fds[0]);
    return fds[1];
}

int GetThreadMessageSocket() {
    static thread_local const int fd = [] {
        const int socket = createFileDescriptor(fileDescriptorFd);
        if (socket < 0) exit(socket);
        return socket;
    }();
    return fd;
}

Common::Input::DriverResult InputCommon::Android::SetVibration(
        const PadIdentifier& identifier,
        const Common::Input::VibrationStatus& vibration) {
    uint16_t value[4] = {
            (uint16_t)vibration.low_frequency,
            (uint16_t)vibration.high_frequency,
            (uint16_t)(vibration.low_amplitude * 0xFF),
            (uint16_t)(vibration.high_amplitude * 0xFF)
    };
    write(vibratorFd, value, sizeof(value));
    return Common::Input::DriverResult::Success;
}

void BackendWindow::OnImageUpdate(AHardwareBuffer *buffer) {
    AHardwareBuffer_sendHandleToUnixSocket(buffer, hardwareBufferFd);
}

// Writes the next file descriptor sent by the frontend over the bootstrap
// channel into the address the caller provides.
void Binder::NativeLibrary_syncFileDescriptor(int64_t addr) {
    *(int*)addr = recvFileDescriptor(fileDescriptorFd);
}

// Provided by libpreload; MAP_FAILED means the fixed guest address space
// reservation failed, in which case the backend cannot run.
extern void* virtual_base;

int main(int argc, char *argv[]) {
    int ret = 0;
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    signal(SIGPIPE, SIG_IGN);
    if (MAP_FAILED == virtual_base)
        return -1;
    if (fcntl(fileDescriptorFd, F_GETFD) < 0)
        return -2;
    if ((hardwareBufferFd = createFileDescriptor(fileDescriptorFd)) < 0)
        return hardwareBufferFd;
    if ((vibratorFd = createFileDescriptor(fileDescriptorFd, &pipe)) < 0)
        return vibratorFd;
    FrontendClient::Instance().NativeLibrary_startMainLooper(&ret);
    return ret;
}

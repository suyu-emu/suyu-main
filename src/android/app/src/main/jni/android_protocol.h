// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <sys/socket.h>

// fd 3 is handed to the backend process by the frontend (fork + fexecve);
// all other channels (per-thread message sockets, hardware buffer socket,
// vibrator pipe) are created by the backend and passed to the frontend as
// file descriptors over this fd.
static const int fileDescriptorFd = 3;

// Frame format on the message sockets: int32 header {method, size} followed
// by `size` payload bytes (a serialized protobuf *Request/*Reply message).
// A positive method id is a call; the negated id acknowledges a call and
// carries the reply payload.
static inline void SendMessage(int fd, int32_t method, const std::string& payload) {
    const int32_t header[2] = {method, static_cast<int32_t>(payload.size())};
    send(fd, header, sizeof(header), MSG_NOSIGNAL);
    if (!payload.empty()) {
        send(fd, payload.data(), payload.size(), MSG_NOSIGNAL);
    }
}

// Returns the frame's method id: > 0 for a call, < 0 for a reply, 0 when the
// peer closed the connection or the frame could not be read.
static inline int32_t RecvMessage(int fd, std::string* payload) {
    int32_t header[2] = {0, 0};
    if (recv(fd, header, sizeof(header), MSG_WAITALL) != sizeof(header)) {
        payload->clear();
        return 0;
    }
    payload->assign(static_cast<size_t>(header[1]), '\0');
    if (header[1] > 0) {
        ssize_t got = 0;
        while (got < header[1]) {
            const ssize_t n = recv(fd, &(*payload)[static_cast<size_t>(got)],
                                   static_cast<size_t>(header[1]) - static_cast<size_t>(got),
                                   MSG_WAITALL);
            if (n <= 0) {
                payload->clear();
                return 0;
            }
            got += n;
        }
    }
    return header[0];
}

static inline void sendFileDescriptor(int fd, int value) {
    struct msghdr msg = {nullptr};
    char control[CMSG_SPACE(sizeof(int))];
    uint8_t unused = 0;
    struct iovec iov = {.iov_base = &unused, .iov_len = sizeof(unused)};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    struct cmsghdr* ctrl_msg = CMSG_FIRSTHDR(&msg);
    ctrl_msg->cmsg_level = SOL_SOCKET;
    ctrl_msg->cmsg_type = SCM_RIGHTS;
    ctrl_msg->cmsg_len = CMSG_LEN(sizeof(int));
    *(int*)CMSG_DATA(ctrl_msg) = value;
    sendmsg(fd, &msg, 0);
}

static inline int recvFileDescriptor(int fd) {
    uint8_t unused;
    struct msghdr msg = {nullptr};
    struct cmsghdr* ctrl_msg = nullptr;
    char control[CMSG_SPACE(sizeof(int))];
    struct iovec iov = {.iov_base = &unused, .iov_len = sizeof(unused)};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    if (recvmsg(fd, &msg, MSG_WAITALL) >= 0 &&
        (ctrl_msg = CMSG_FIRSTHDR(&msg)) != nullptr &&
        ctrl_msg->cmsg_level == SOL_SOCKET && ctrl_msg->cmsg_type == SCM_RIGHTS) {
        return *(int*)CMSG_DATA(ctrl_msg);
    }
    return -1;
}

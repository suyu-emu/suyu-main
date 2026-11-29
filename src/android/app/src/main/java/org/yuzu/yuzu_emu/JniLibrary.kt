// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

@file:Keep
@file:JvmName("JniLibrary")
package org.yuzu.yuzu_emu

import androidx.annotation.Keep

@Keep
external fun nativeRecvHardwareBuffer(fd: Int): android.hardware.HardwareBuffer?

@Keep
external fun nativeRecvFileDescriptor(fd: Int) : Int

@Keep
external fun nativeSendFileDescriptor(fd: Int, value: Int)

/**
 * Reads one frame from a message socket. header[0] receives the method id
 * (positive for a call, negative for a reply, zero if the peer died) and
 * header[1] the payload size. Returns the payload, or null when empty.
 */
@Keep
external fun nativeRecvMessage(fd: Int, header: IntArray): ByteArray?

@Keep
external fun nativeSendMessage(fd: Int, num: Int, payload: ByteArray?)

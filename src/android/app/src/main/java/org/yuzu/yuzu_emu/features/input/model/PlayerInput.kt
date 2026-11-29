// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package org.yuzu.yuzu_emu.features.input.model

typealias PlayerInput = org.yuzu.yuzu_emu.ipc.PlayerInput

// Protobuf messages implement value-based equals()/hashCode(), so the
// array-aware extensions that were needed for the AIDL parcelables are gone.

fun PlayerInput.hasMapping(): Boolean {
    var hasMapping = false
    buttonsList.forEach {
        if (it != "[empty]" && it.isNotEmpty()) {
            hasMapping = true
        }
    }
    analogsList.forEach {
        if (it != "[empty]" && it.isNotEmpty()) {
            hasMapping = true
        }
    }
    motionsList.forEach {
        if (it != "[empty]" && it.isNotEmpty()) {
            hasMapping = true
        }
    }
    return hasMapping
}

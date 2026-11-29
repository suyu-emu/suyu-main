// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package org.yuzu.yuzu_emu.model

typealias Patch = org.yuzu.yuzu_emu.ipc.Patch

const val PATCH_SOURCE_UNKNOWN = 0
const val PATCH_SOURCE_NAND = 1
const val PATCH_SOURCE_SDMC = 2
const val PATCH_SOURCE_EXTERNAL = 3
const val PATCH_SOURCE_PACKED = 4

val Patch.isRemovable: Boolean
    get() = source != PATCH_SOURCE_EXTERNAL && source != PATCH_SOURCE_PACKED

// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package org.yuzu.yuzu_emu.features.input

import android.view.InputDevice
import org.yuzu.yuzu_emu.YuzuApplication
import org.yuzu.yuzu_emu.R
import org.yuzu.yuzu_emu.ipc.KeyCode.*
import org.yuzu.yuzu_emu.utils.InputHandler.getGUID

val keycodeArray = intArrayOf(
    KEYCODE_DPAD_UP.number,       KEYCODE_DPAD_DOWN.number,     KEYCODE_DPAD_LEFT.number,    KEYCODE_DPAD_RIGHT.number,
    KEYCODE_BUTTON_A.number,      KEYCODE_BUTTON_B.number,      KEYCODE_BUTTON_X.number,     KEYCODE_BUTTON_Y.number,
    KEYCODE_BUTTON_L1.number,     KEYCODE_BUTTON_R1.number,     KEYCODE_BUTTON_L2.number,    KEYCODE_BUTTON_R2.number,
    KEYCODE_BUTTON_THUMBL.number, KEYCODE_BUTTON_THUMBR.number, KEYCODE_BUTTON_START.number, KEYCODE_BUTTON_SELECT.number,
)

interface YuzuInputDevice {
    fun getName(): String

    fun getGUID(): String

    fun getPort(): Int

    fun getAxes(): IntArray = IntArray(0)

    fun getKeys(): IntArray = IntArray(0)
}

class YuzuPhysicalDevice(
    private val device: InputDevice,
    private val port: Int
) : YuzuInputDevice {

    override fun getName(): String {
        return device.name
    }

    override fun getGUID(): String {
        return device.getGUID()
    }

    override fun getPort(): Int {
        return port
    }

    override fun getAxes(): IntArray = device.motionRanges.map { it.axis }.toIntArray()

    override fun getKeys(): IntArray {
        val availableKeys = mutableSetOf<Int>()
        val hasKeys = device.hasKeys(*keycodeArray)
        for (i in 0 until keycodeArray.size) {
            if (hasKeys[i]) {
                availableKeys.add(keycodeArray[i])
            }
        }
        return availableKeys.toIntArray()
    }
}

class YuzuInputOverlayDevice(
    private val port: Int
) : YuzuInputDevice {

    override fun getName(): String {
        return YuzuApplication.appContext.getString(R.string.input_overlay)
    }

    override fun getGUID(): String {
        return "00000000000000000000000000000000"
    }

    override fun getPort(): Int {
        return port
    }
}

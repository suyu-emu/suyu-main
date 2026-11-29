// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

package org.yuzu.yuzu_emu

import org.yuzu.yuzu_emu.applets.keyboard.KeyboardConfig
import org.yuzu.yuzu_emu.applets.keyboard.KeyboardData
import org.yuzu.yuzu_emu.applets.keyboard.SoftwareKeyboard
import org.yuzu.yuzu_emu.disk_shader_cache.DiskShaderCacheProgress
import org.yuzu.yuzu_emu.features.input.NativeInput

class Frontend {
    fun NativeLibrary_startMainLooper(): Int {
        return NativeLibrary.startMainLooper()
    }

    fun NativeLibrary_updateProgress(max: Long, progress: Long): Boolean {
        return NativeLibrary.updateProgress(max, progress)
    }

    fun NativeLibrary_exitEmulationActivity(resultCode: Int) {
        NativeLibrary.exitEmulationActivity(resultCode)
    }

    fun NativeLibrary_onEmulationStarted() {
        NativeLibrary.onEmulationStarted()
    }

    fun NativeLibrary_onEmulationStopped(status: Int) {
        NativeLibrary.onEmulationStopped(status)
    }

    fun NativeLibrary_onProgramChanged(programIndex: Int) {
        NativeLibrary.onProgramChanged(programIndex)
    }

    fun NativeLibrary_getParentDirectory(path: String): String {
        return NativeLibrary.getParentDirectory(path)
    }

    fun NativeLibrary_getFilename(path: String): String {
        return NativeLibrary.getFilename(path)
    }

    fun NativeLibrary_getSize(path: String): Long {
        return NativeLibrary.getSize(path)
    }

    fun NativeLibrary_isDirectory(path: String): Boolean {
        return NativeLibrary.isDirectory(path)
    }

    fun NativeLibrary_exists(path: String): Boolean {
        return NativeLibrary.exists(path)
    }

    fun NativeLibrary_openContentUri(path: String, mode: String, fdAddr: Long) {
        return NativeLibrary.openContentUri(path, mode, fdAddr)
    }

    fun NativeLibrary_setCurrentThreadName(name: String): Long {
        val thread = Thread.currentThread()
        if (name.isNotEmpty()) thread.name = name
        return thread.id
    }

    fun NativeInput_getAxesOfController(guid: String): IntArray {
        return NativeInput.getAxesOfController(guid)
    }

    fun NativeInput_getKeysOfController(guid: String): IntArray {
        return NativeInput.getKeysOfController(guid)
    }

    fun NativeInput_getPropertyOfControllers(): Array<String> {
        return NativeInput.getPropertyOfControllers()
    }

    fun SoftwareKeyboard_executeNormal(config: KeyboardConfig): KeyboardData {
        return SoftwareKeyboard.executeNormal(config)
    }

    fun SoftwareKeyboard_executeInline(config: KeyboardConfig) {
        SoftwareKeyboard.executeInline(config)
    }

    fun DiskShaderCacheProgress_loadProgress(stage: Int, progress: Int, max: Int) {
        DiskShaderCacheProgress.loadProgress(stage, progress, max)
    }

    fun NetPlayManager_addNetPlayMessage(type: Int, message: String) {
        NativeLibrary.addNetPlayMessage(type, message)
    }

    fun NetPlayManager_clearChat() {
        NativeLibrary.clearChat()
    }
}

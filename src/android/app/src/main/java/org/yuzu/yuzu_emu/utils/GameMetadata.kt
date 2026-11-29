// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package org.yuzu.yuzu_emu.utils

import android.os.RemoteException
import org.yuzu.yuzu_emu.Backend

object GameMetadata {
    fun getIsValid(path: String): Boolean {
        try {
            return Backend.stub.GameMetadata_getIsValid(path)
        } catch (e: RemoteException) {
            Backend.handleException(e)
            return false
        }
    }

    fun getTitle(path: String): String {
        try {
            return Backend.stub.GameMetadata_getTitle(path)
        } catch (e: RemoteException) {
            Backend.handleException(e)
            return ""
        }
    }

    fun getProgramId(path: String): String {
        try {
            return Backend.stub.GameMetadata_getProgramId(path)
        } catch (e: RemoteException) {
            Backend.handleException(e)
            return ""
        }
    }

    fun getDeveloper(path: String): String {
        try {
            return Backend.stub.GameMetadata_getDeveloper(path)
        } catch (e: RemoteException) {
            Backend.handleException(e)
            return ""
        }
    }

    fun getVersion(path: String, reload: Boolean): String {
        try {
            return Backend.stub.GameMetadata_getVersion(path, reload)
        } catch (e: RemoteException) {
            Backend.handleException(e)
            return ""
        }
    }

    fun getIcon(path: String): ByteArray {
        try {
            return Backend.stub.GameMetadata_getIcon(path)
        } catch (e: RemoteException) {
            Backend.handleException(e)
            return ByteArray(0)
        }
    }

    fun getIsHomebrew(path: String): Boolean {
        try {
            return Backend.stub.GameMetadata_getIsHomebrew(path)
        } catch (e: RemoteException) {
            Backend.handleException(e)
            return false
        }
    }

    fun resetMetadata() {
        try {
            Backend.stub.GameMetadata_resetMetadata()
        } catch (e: RemoteException) {
            Backend.handleException(e)
        }
    }
}

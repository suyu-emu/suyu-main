// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

package org.yuzu.yuzu_emu.overlay.model

typealias OverlayControlData = org.yuzu.yuzu_emu.ipc.OverlayControlData

fun OverlayControlData.positionFromLayout(layout: OverlayLayout): Pair<Double, Double> =
    when (layout) {
        OverlayLayout.Landscape -> Pair(landscapePositionX, landscapePositionY)
        OverlayLayout.Portrait -> Pair(portraitPositionX, portraitPositionY)
        OverlayLayout.Foldable -> Pair(foldablePositionX, foldablePositionY)
    }

fun OverlayControlData.initialize(
    id: String,
    enabled: Boolean,
    landscapePosition: Pair<Double, Double>,
    portraitPosition: Pair<Double, Double>,
    foldablePosition: Pair<Double, Double>,
    individualScale: Float
): OverlayControlData = toBuilder()
    .setId(id)
    .setEnabled(enabled)
    .setLandscapePositionX(landscapePosition.first)
    .setLandscapePositionY(landscapePosition.second)
    .setPortraitPositionX(portraitPosition.first)
    .setPortraitPositionY(portraitPosition.second)
    .setFoldablePositionX(foldablePosition.first)
    .setFoldablePositionY(foldablePosition.second)
    .setIndividualScale(individualScale)
    .build()

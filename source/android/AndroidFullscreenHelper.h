#pragma once

/**
 * @file AndroidFullscreenHelper.h
 * @brief Android-only immersive fullscreen control.
 *
 * Qt's showFullScreen() works for a live window, but on a cold start the
 * immersive flags are easily lost because the Android window is not attached
 * yet. MainWindow uses this helper to (re)apply the saved fullscreen state once
 * the window exists.
 *
 * No-op on every other platform.
 */

namespace AndroidFullscreenHelper {

/// Enter (true) or leave (false) immersive fullscreen.
void applyFullscreen(bool enabled);

} // namespace AndroidFullscreenHelper

// SPDX-License-Identifier: AGPL-3.0-or-later
// The overlay UI the engine builds in (src/core/worker.cpp includes this file): the
// Discord call overlay, standalone pill lab, or the engine host-test demo.
#include "overlay_ui.hpp"

#if defined(OVERLAY_APP_LAB)
#include "pill_lab.inc"
#elif defined(OVERLAY_APP_DYNAMIC_TEXTURE_PROBE)
#include "pui_dynamic_texture_probe.inc"
#elif defined(OVERLAY_APP_RENDER_PROBE)
#include "pui_rendering_probe.inc"
#elif defined(OVERLAY_APP_VIDEO_PLAYBACK)
#include "pui_video_playback_app.inc"
#elif defined(OVERLAY_APP_VINTENDO)
#include "vintendo_provider_hub.inc"
#elif defined(OVERLAY_APP_DEMO)
#include "demo_app.inc"
#else
#include "discord_app.inc"
#endif

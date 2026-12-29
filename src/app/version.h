#pragma once

#ifndef RECBAI_VERSION
#define RECBAI_VERSION "2.11.1"
#endif

#ifndef RECBAI_GITHUB_REPO
#define RECBAI_GITHUB_REPO ""
#endif

namespace fr {

inline constexpr const char* kAppVersion = RECBAI_VERSION;
inline constexpr const char* kGithubRepo = RECBAI_GITHUB_REPO;

// Update this list on every patch/release (keep the 5 most recent updates).
// Shown automatically once after updating and anytime via Version Pill or Settings.
inline constexpr const wchar_t* kWhatsNewNotes =
    L"v2.11.1 (Latest)\n"
    L"\u2022 Facebook Live 1080p60 Streaming Fix & Optimization: changed default Stream Size from 936p (which Facebook Live downscales to 720p) to exact 1080p (1920x1080); locked live stream output dimensions in RecorderEngine so Active Game window crops or sub-1080p games always scale cleanly to exact 1920x1080 instead of dropping Facebook to 720p; added H.264 Level 4.2 for 1080p60 on AMD AMF and populated FLV videodatarate metadata in AsyncWriter; added 9,000 Kbps (1080p60 Max) bitrate preset and auto-synced Stream Size to 1080p when selecting a 1080p bitrate for Facebook Live.\n\n"
    L"v2.11.0\n"
    L"\u2022 Silky Charcoal Studio Polish & Full Audit Release: refined the charcoal + Winter Snow aesthetic with subtle frosted top-edge card sheens, organic parallax wind-gust snow drift, elastic pill-stretch toggles with per-channel accents (Blue Mic, Amber Game Audio, Green Preview), soft slider hover glow halos, blue Live hero ripples, smooth slider & tab-reveal animations, and tactile hover/press springs across all 23 remaining Library and Settings buttons; balanced multi-button rows edge-to-edge across Video, Stream, General, and aligned the Record Output Mode bar flush with the status bar; eliminated DirectWrite layoutCache_ thrashing on dynamic labels (raising cache cap to 512); fixed blank D2DERR_RECREATE_TARGET recovery and RegisterClassExW handling in D2dDropdown and TrimStudio; and made the footer hotkey strip context-aware (Live/BRB/Replay).\n\n"
    L"v2.10.2\n"
    L"\u2022 Scrollable What's New & Updated About Dialog: added smooth mouse-wheel, keyboard (Up/Down/PageUp/PageDown/Home/End), and draggable Direct2D scrollbar scrolling with cached DirectWrite text layout, bold/amber-styled release headers, subtle top/bottom edge fade gradients, idle-zero animation timer, D2DERR_RECREATE_TARGET repaint recovery, unified window-class registration, and refreshed About RecBai studio details.\n\n"
    L"v2.10.1\n"
    L"\u2022 In-Game Status Overlay Reliability Fixes: added active Z-order recovery (EnsureTopmost) so borderless fullscreen games and game overlays cannot bury the status pill behind the game window; added live monitor/resolution tracking (RefreshActiveOverlayMonitor + WM_DISPLAYCHANGE) so stretched 4:3 resolutions, late game launches, and multi-monitor games never push the overlay off-screen; fixed blank overlay frames after fullscreen D2DERR_RECREATE_TARGET transitions; and added WM_MOUSEACTIVATE no-activate protection.\n\n"
    L"v2.10.0\n"
    L"\u2022 Instant Replay Buffer, Inline Mixer Sliders & Custom BRB Image: wired the zero-copy ReplayBuffer end-to-end with backpressure-safe saving, an Instant Replay toggle and duration selector (15s/30s/60s/90s) in Settings -> General, configurable Save Replay global hotkey (default F9), and an in-session Replay button on a joinable background thread; added interactive inline Mic and Game Audio volume sliders (0-150%) directly on the main right-hand mixer card for live rebalancing; and added Custom BRB Privacy Image support (PNG/JPG/BMP via WIC + centered aspect-fill GPU scaling to NV12) with Browse/Clear controls in Settings -> Stream.\n\n"
    L"v2.9.1\n"
    L"\u2022 Full-Codebase Audit & Optimization Release: fixed Active Game capture exclusion timing so RecBai never shows over game recordings; restored transient DXGI/WGC texture safety in ColorConverter downscaling; prevented 6-second shutdown hangs on dropped RTMPS sockets and added automatic silent AAC compliance when going live muted; fixed non-waitable swapchain VSync double-wait and precomputed the 48-flake Winter Snow table; fixed Game Audio toggle animations and immediate hit-test layout sync on tab, preview, and output mode switches; and updated About/What's New dialogs dynamically.\n\n"
    L"v2.9.0\n"
    L"\u2022 Two-Column Studio Dashboard Redesign: replaced the crowded top pill bars with a clean left-aligned underline navigation bar (Record | Library | Settings) and a balanced two-column dashboard — Left Studio Control card (Capture Source switcher, target row, animated REC/LIVE/LIVE+REC hero button, and Output Mode switcher) paired with a Right Quick Audio & Stream Mixer card (Microphone, Game Audio, Live Preview, and Stream Destination/Quality rows with animated toggle switches, live peak meters, inline Test button, and integrated Live Preview mode).\n\n"
    L"v2.8.2\n"
    L"\u2022 Critical Active Game & Local Audio Fixes: restored the missing local-recording audio branch in RecorderEngine so system game audio and microphone always record into MP4/MKV clips (and wired BRB mute + stream mic ducking cleanly); upgraded Active Game capture to lock onto the detected game window with live GPU window cropping over DXGI on Windows 10 (no whole-screen capture and zero yellow border) and borderless WGC isolation on Windows 11, while excluding the RecBai window during Active Game recording.\n\n"
    L"v2.8.1\n"
    L"\u2022 Deep Stability & Compiler Audit Release: fixed NVENC SDK 13 enableFillerDataInsertion field placement and preserved exact session params in nvEncReconfigureEncoder for dynamic bitrate; prevented AMD AMF ForceNextKeyframe from polluting the surface pool; enabled Media Foundation ForceNextKeyframe on synchronous MFTs; fixed zero-copy ContainsIdrNal(pkt.Payload()) detection and ReplayBuffer shared-buffer accounting; drained stale SPSC queue packets before Auto-Reconnect restarts; fixed Live+Rec max-reconnect exit and BRB disconnect/telemetry tracking; eliminated detached Test Server thread shutdown race via shared lifetime state; widened StatusOverlay for RECONN/BRB/LIVE badges; and added live ABR bitrate readout.\n\n"
    L"v2.8.0\n"
    L"\u2022 Pro Live Streaming Engine: added Auto-Reconnect with exponential backoff (3s/6s/12s) so brief drops never kill your broadcast; OBS-style Dynamic Bitrate Adaptation (Auto-ABR) across AMD AMF, NVIDIA NVENC, and Media Foundation; smart congestion queue flushing to prevent viewer delay buildup; Pre-Stream Test Server button with live latency readout; dedicated Stream Resolution selector including the 936p (1664x936) sweet spot; BRB / Privacy Screen toggle & hotkey (GPU standby frame + auto mic mute while keeping stream alive); gentle -5 dB Stream Mic Ducking; color-coded Stream Health dot in overlay & status pill; and zero-copy shared packet/audio buffers in Live + Rec mode.\n\n"
    L"v2.7.1\n"
    L"\u2022 Critical Encoder, Streaming & Stability Fixes: fixed NVENC CBR rate-control branch placement (with filler data insertion and 0 B-frames for low-latency streaming); upgraded AMD AMF streaming path to Low-Latency usage, 0 B-frames, Enforce HRD, and CBR-preserving Stage 2 fallback; added automatic 5.1/7.1-to-stereo audio downmixing, immediate packet flushing, audio write disconnect detection, and hang-free stop on network drop in FLV/RTMPS streaming; fixed Live-only audio buffer recycling, bitrate/packet telemetry, EcoQoS restore, LIVE status overlay indicator, and guarded Pause & Post-Record Trim Studio during pure live streams.\n\n"
    L"v2.7.0\n"
    L"\u2022 Facebook Live & Custom RTMPS Streaming: added OBS-style live streaming over encrypted FLV/RTMPS (port 443) with strict hardware H.264 CBR, 2-second keyframe GOP, and 128 Kbps AAC stereo audio across AMD AMF, NVIDIA NVENC, and Media Foundation; added a Record | Go Live | Live+Rec output switcher in the top navigation bar (supporting simultaneous Live + Local Recording from a single hardware encode); added a Facebook Live Blue animated hero button state; added Settings -> Stream with one-click Paste Key/URL, masked Stream Key privacy, Bitrate selector, and direct Facebook Live Producer launch; and added Suite 12 unit tests.\n\n"
    L"v2.6.0\n"
    L"\u2022 Pro Engine, Quality & Efficiency Upgrade: added Windows MMCSS Pro Audio/Capture thread scheduling and DXGI GPU priority boosting so heavy games never starve recording; switched MP4 to crash-safe fragmented output (+frag_keyframe+empty_moov+default_base_moof) with a 1 MB sequential write buffer for instant Stop and crash resilience; upgraded GPU downscaling to a 16-tap Catmull-Rom Bicubic shader with anti-ringing clamp and always-cached D3D11 input views; added Encoder Preset control (Auto / Quality / Balanced / Speed) in Settings -> Video & Output with explicit BT.709 color signaling for AMF & NVENC; added Windows EcoQoS + idle working-set trimming when hidden to tray; and added the ReplayBuffer circular RAM packet ring with Suite 11 unit tests.\n\n"
    L"v2.5.7\n"
    L"\u2022 Zero Yellow Border & Native VSync Engine: Active Game recording now prioritizes zero-copy DXGI Desktop Duplication so Windows never draws a yellow WGC capture border around your game (with borderless WGC request hardened for Window mode too); replaced legacy 16 ms WM_TIMER UI animations with a native DXGI Waitable-Object VSync loop using QPC delta-time smoothing (silky 60/75/120/144/165 Hz lock with 0% unfocused idle); and optimized pause/resume pacing and AMD AMF surface pool texture lookups.\n\n"
    L"v2.5.6\n"
    L"\u2022 Clean Active Game Live Preview & Winter Snow Theme: Active Game preview now captures borderless fullscreen games directly via isolated WGC window capture so the RecBai window and taskbar never appear inside the preview (while keeping RecBai 100% screenshotable), plus a new toggleable Winter Snow Theme (Settings -> General) with subtle frosted top accents and 60 FPS multi-layer falling snow across the entire UI.\n\n"
    L"v2.5.5\n"
    L"\u2022 Crisp Water-Drop Bubble Sound Effects & Deep App Optimization: replaced the sine beep with pre-cached Option 1 water-drop bubble cues (zero per-click heap allocation or trig math) across Start, Stop, Pause, Resume, Mic Mute/Unmute, and Trim Save; auto-paused idle 60 FPS UI animations when RecBai is unfocused so background GPU overhead drops to 0% while gaming; fixed 4-corner rounding on dropdowns, context menus, and the status overlay; widened context menus to 204 DIP so every label reads cleanly; and added Suite 10 unit tests.\n\n"
    L"v2.5.4\n"
    L"\u2022 Interactive Recent Captures & 60 FPS Smooth Animations: left-click any Recent Capture card to play immediately (with smooth hover thumbnail zoom and circular Play overlay), right-click any Recent Capture or Library clip for a dark Direct2D context menu (Play Video, Trim & Rename, Copy Video File for instant Discord/Explorer paste, Copy File Path, Show in Explorer, Delete Clip), and added smooth 60 FPS per-control hover fades and tactile click-press animations across every button, pill, and card.\n\n"
    L"v2.5.3\n"
    L"\u2022 Side-by-Side Minimal Studio Preview: large exact 16:9 Live Preview stage on the left paired with a unified right control column (Active Game / Entire Screen / Custom Window switcher, detected target + refresh row, and large animated crimson REC button with stacked dot + REC label), dashed empty slots in Recent Captures, and resize-safe pill animations.\n\n"
    L"v2.5.2\n"
    L"\u2022 Unified Minimal Preview & Full 4-Corner Rounding: replaced the split-view Live Preview with a centered single-column layout (single-row source bar, exact 16:9 zero-letterbox preview stage, and centered animated crimson REC capsule below), fixed all 4 rounded window corners on Windows 10/11 (DwmExtendFrameIntoClientArea + true ellipse diameter fallback), upgraded Recent Captures to edge-to-edge aspect-fill thumbnails, and centered the REC glyph.\n\n"
    L"v2.5.1\n"
    L"\u2022 Screenshotable Main Window & Preview Fix: removed WDA_EXCLUDEFROMCAPTURE from the main RecBai window so screenshots always include the app (while keeping the in-game Status Overlay hidden from recordings), isolated DXGI Live Preview onto its own D3D11 device so cursor shaders never corrupt Direct2D or the red REC button, and upgraded Live Preview to a clean split-view layout inside the Hero card.\n\n"
    L"v2.5.0\n"
    L"\u2022 Minimalist Single-Action Studio Redesign: spacious dark canvas with centered Record | Library | Settings pill navigation, Active Game / Entire Screen / Custom Window mode switcher, centerpiece animated crimson REC button (60 FPS radial breathing aura, tactile hover/press spring, dot-to-square morph, and dual expanding radar ripples while recording), 4 flat quick-toggle pills (Mic, Game Audio, Live Preview, Quality), Recent Captures thumbnail shelf on the Record screen, and organized 3-sub-tab Settings (Video & Output, Audio Mixer, General).\n"
    L"\u2022 Bug Fixes & Hardening: added WM_DPICHANGED support to Trim Studio, reset live bitrate telemetry cleanly on Stop, preserved previous Game Audio preset when toggling mute, and refreshed Recent Captures immediately at startup and after recording/trimming.\n\n"
    L"v2.4.2\n"
    L"\u2022 Release-Ready Polish & Deep Fixes: bundled RecBai.manifest, RecBai.rc, and uncompressed 32-bit DIB RecBai.ico (zero RC2176 errors), added system tray right-click menu, High-DPI Trim Studio preview scaling with live I/O loop syncing, 1:1 ClipAudioPlayer fast path, per-stream LosslessTrimVideo rescale caching, Release-enforced unit tests (zero C4189 warnings), and full dead-code/theme cleanup.\n\n"
    L"v2.4.1\n"
    L"\u2022 Deep Engine & UI Optimization: eliminated 10 Hz Status Overlay backbuffer reallocations during gameplay, zero-allocation Direct2D layout passes, 1-frame DXGI UI latency, denormal-free Clean Mic DSP with 1:1 48 kHz fast path, instant audio pause gating with mic ring flush, full-length Trim Studio waveforms for long recordings, CQP-aware AMF VBAQ tuning, and unified charcoal + amber theme polish.\n\n"
    L"v2.4.0\n"
    L"\u2022 Minimal Studio UI Redesign (Direct2D 1.1): deep neutral charcoal palette with warm amber accents, unified top transport bar (live timer + REC/Stop + Pause across all tabs), top segmented tab navigation replacing the left sidebar, single-row Source bar, symmetrical side-by-side Game & Mic mixer channels, and redesigned Trim Studio waveform timeline with amber selection brackets and handles.\n\n"
    L"v2.3.1\n"
    L"\u2022 Deep engine hardening: fixed AudioMixer::Clear data race, eliminated separate-track WASAPI heap allocations with SPSC buffer recycling, disabled per-thumbnail D3D11 device creation in Clips, and upgraded Trim Studio with QPC-extrapolated IAudioClock sync, EOF audio drain, I/O/Home/End shortcuts, and live Mic Mute toggle.\n\n"
    L"v2.3.0\n"
    L"\u2022 Lock-free SPSC AudioMixer ring buffer + 3-band spectral/transient Clean Mic DSP (suppresses fan noise & keyboard clicks), Separate Audio Tracks (Mixed + Game + Mic), and Global Mic Mute / Push-to-Talk hotkey with Status Overlay MUTE indicator.\n"
    L"\u2022 Live Mbps bitrate telemetry, disk-persisted Clips thumbnails, Trim Studio IAudioClock A/V sync, D3D11 GPU YUV->BGRA preview scaling, Left/Right frame stepping, Save Copy, and automated CTest unit tests in CI.\n\n"
    L"v2.2.2\n"
    L"\u2022 Fixed headphone mic buzzing/hum with an 85 Hz HPF, 60/120 Hz hum notch filters, DC blocker, smooth gate, and 20 ms mic buffer.\n\n"
    L"v2.2.1\n"
    L"\u2022 Hardened v2.2.0 build & runtime stability, Trim Studio thread safety, and Clips smooth-scroll clipping.\n\n"
    L"v2.2.0\n"
    L"\u2022 Direct2D Status Overlay & 4-corner picker, Trim Studio sequential ~30 FPS video + WASAPI audio playback, Clips sorting, bulk delete, and 60 FPS UI animations.";

}  // namespace fr

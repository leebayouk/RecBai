# RecBai

Ultra-lightweight native Windows 10/11 screen and game recorder written in C++20, Pure Win32, Direct2D 1.1, DirectWrite, and Direct3D 11. Designed for zero-copy GPU capture, tiny sharp recordings, 0% idle CPU overhead, and a modern Fluent Dark Mica studio interface.

<p align="center">
  <img src="assets/screenshot.png" alt="RecBai Screenshot" width="540" />
</p>

## Features

- **Pure Win32 + Direct2D 1.1 / D3D11 + DirectWrite UI:** No Electron or WebView bloat. GPU-rendered Fluent Dark Mica Alt studio with a Left Navigation Sidebar (**Record**, **Clips**, **Settings**), custom Direct2D dropdowns, vector icons, smooth sliders, segmented LED VU meters, native Windows 11 DWM rounded corners, and full Per-Monitor DPI v2 scaling.
- **Zero-Copy Direct3D 11 Capture & On-Demand Live Preview:**
  - **Entire Screen (Multi-Monitor):** DXGI Desktop Duplication with a built-in Display Picker, pure-GPU alpha-blended cursor compositing, and idle cursor-only frame throttling.
  - **Active Game (Auto):** Tracks borderless/windowed games via Windows.Graphics.Capture (WGC) and switches to DXGI Desktop Duplication for exclusive fullscreen.
  - **Specific Window:** Captures any selected window via WGC with clean content-size cropping and Windows 11 dirty-region tracking.
  - **Live Confidence Preview (Optional):** Toggle on while idle to verify your capture target at 15 FPS via zero-copy D3D11-to-D2D1 VRAM transfer (automatically stops when recording starts or the window minimizes).
- **Direct Hardware GPU Encoding (HEVC, H.264, AV1):**
  - **NVIDIA NVENC:** 2-slot async bitstream ring with Win32 completion events, zero-copy D3D11 on desktops, DXGI shared-handle + pipelined 2-slot staging fallback on Optimus laptops, adaptive P3/P4/P5 presets, single-pass CQP, Spatial AQ, and RTX 40/50 AV1.
  - **AMD AMF:** Pre-allocated 8-surface DX11 ring pool, adaptive 120–165 FPS low-latency speed presets, VBAQ, and RX 7000/9000 AV1.
  - **Intel QSV / Media Foundation MFT:** Hardware MFT fallback with adapter LUID matching.
  - **Header GPU Switcher:** Click the GPU pill in the header to switch encoder GPUs on multi-GPU / hybrid laptops.
- **Click-Through In-Game Status Overlay:** Optional top-right status badge (`REC` or `PAUSED`) using `WDA_EXCLUDEFROMCAPTURE` so it stays visible while gaming without appearing in your recordings.
- **30 to 165 FPS Support:** Select `30`, `48`, `60`, `75`, `90`, `120`, `144`, or `165` FPS with 1 ms recording timer resolution and VSync-aware pacing.
- **Clips Library, Auto-Naming & Review/Trim Studio:**
  - Browse recent recordings in the **Clips** tab to **Play**, **Trim**, or **Delete** with live free-space tracking.
  - Automatically names clips after the active game or window, and opens **Review & Trim** (manual or post-recording) for frame-scrubbing preview, inline rename, custom Start/End timestamps, and lossless FFmpeg stream-copy trimming (`+faststart` MP4 / Opus MKV).
- **Low-Latency Audio Mixer & Clean Mic DSP:**
  - 10 ms WASAPI system loopback + microphone mixer with hardware QPC timestamps, independent volume sliders (`0%`–`150%`), segmented LED VU meters, and built-in **Clean Mic** noise gate, auto-leveler, and soft limiter.
- **Reliable Global Hotkeys & Auto-Updater:**
  - Defaults to `F11` (Start/Stop) and `F12` (Pause/Resume) with `MOD_NOREPEAT` and a low-level keyboard hook fallback (rebindable in **Settings**).
  - Checks GitHub Releases automatically on launch or manually via **Update** with a live header progress bar and **What's New** popup.

## Quick Start

1. Download the latest `RecBai-win64.zip` from [GitHub Releases](https://github.com/leebayouk/RecBai/releases/latest).
2. Extract to any folder and run `RecBai.exe`.
3. Press `F11` to start/stop recording and `F12` to pause/resume. Videos save automatically to `Videos\RecBai`.

## System Requirements

- Windows 10 (1903+) or Windows 11 (x64)
- Direct3D 11 GPU with hardware video encoder (NVIDIA NVENC, AMD VCE/VCN, or Intel Quick Sync)

## Building from Source

Requires Visual Studio 2022 (MSVC x64), CMake 3.24+, FFmpeg dev libraries, AMD AMF headers, and NVIDIA Video Codec SDK headers (automated in `.github/workflows/release.yml`):

```powershell
cmake -S . -B build -A x64 `
  -DFR_USE_FFMPEG=ON `
  -DCMAKE_PREFIX_PATH="path/to/ffmpeg" `
  -DAMF_SDK_DIR="path/to/AMF/amf/public/include" `
  -DNVENC_SDK_DIR="path/to/nv-codec-headers/include/ffnvcodec"
cmake --build build --config Release --parallel
```

## Changelog

See [CHANGELOG.md](CHANGELOG.md) for full release notes.

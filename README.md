# RecBai

Ultra-lightweight native Windows 10/11 screen and game recorder written in C++20 and Win32. Designed for zero-copy GPU capture, tiny sharp recordings, 0% idle CPU overhead, and simple one-click controls.

<p align="center">
  <img src="assets/screenshot.png" alt="RecBai Screenshot" width="540" />
</p>

## Features

- **Pure C++20 & Native Win32 UI:** No Electron or WebView bloat. Dark Mica interface with native Windows 11 DWM rounded corners, horizontal resizing, and full Per-Monitor DPI v2 scaling for dual-monitor setups.
- **Zero-Copy Direct3D 11 Capture:**
  - **Entire Screen:** DXGI Desktop Duplication with pure-GPU alpha-blended cursor compositing and idle cursor-only frame throttling.
  - **Active Game (Auto):** Automatically tracks borderless/windowed games via Windows.Graphics.Capture (WGC) and switches to DXGI Desktop Duplication for exclusive fullscreen.
  - **Specific Window:** Captures any selected window via WGC with clean content-size cropping.
- **Direct Hardware GPU Encoding (HEVC, H.264, AV1):**
  - **NVIDIA NVENC:** Zero-copy D3D11 on desktops and pipelined 2-slot cross-GPU staging on Optimus laptops, adaptive P3/P4/P5 presets, single-pass CQP, Spatial AQ, 10-bit HEVC, and RTX 40/50 AV1.
  - **AMD AMF:** Pre-allocated 8-surface DX11 ring pool, adaptive 120–165 FPS low-latency speed presets, VBAQ, 4-ref frames, 10-bit HEVC, and RX 7000/9000 AV1.
  - **Intel QSV / Media Foundation MFT:** Hardware MFT fallback with adapter LUID matching.
  - **Header GPU Switcher:** Click the GPU pill in the header to switch encoder GPUs on multi-GPU / hybrid laptops.
- **30 to 165 FPS Support:** Select `30`, `48`, `60`, `75`, `90`, `120`, `144`, or `165` FPS with 1 ms recording timer resolution and VSync-aware pacing.
- **Compact High-Quality Output:**
  - Bandicam-style 10%–100% quality slider (default `80%` / `QP 21`) with 5-second closed-GOP IDR intervals and `+faststart` MP4 or Opus MKV.
  - **Auto-Stop Presets:** Time limits (`30s`–`120s`) and Discord file-size targets (`20 MB`, `25 MB`, `50 MB`, `100 MB`, `1 GB`).
  - **One-Click Copy:** Copy the last saved recording directly to the Windows clipboard (`Ctrl+V` into Discord or Explorer).
- **Real-Time Audio Mixer & Clean Mic DSP:**
  - WASAPI system loopback + microphone capture with independent volume sliders (`0%`–`150%`) and live VU meters.
  - Built-in **Clean Mic** noise gate, auto-leveler (AGC), and soft limiter.
  - Optional **Split Audio (MKV)** writes Game Audio and Microphone as separate tracks.
- **Reliable Global Hotkeys:** Defaults to `F11` (Start/Stop) and `F12` (Pause/Resume) with `MOD_NOREPEAT` and a low-level keyboard hook fallback so `F12` works reliably even when reserved by Windows. Click either hotkey button in **More** to rebind.
- **Built-In GitHub Auto-Updater & What's New:** Checks GitHub Releases automatically on launch or manually via the header **Update** button, and displays a **What's New** summary once after each update (also available via Logo -> What's New).

## Quick Start

1. Download the latest `RecBai-win64.zip` from [GitHub Releases](https://github.com/leebayouk/RecBai/releases/latest).
2. Extract to any folder and run `RecBai.exe`.
3. Press `F11` to start/stop recording and `F12` to pause/resume. Recordings save automatically to `Videos\RecBai`.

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

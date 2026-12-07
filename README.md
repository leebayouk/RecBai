# RecBai

Ultra-lightweight native Windows 10/11 screen and game recorder written in C++20 and Win32. Designed for zero-copy GPU capture, tiny sharp recordings, 0% idle CPU overhead, and simple one-click controls.

<p align="center">
  <img src="assets/screenshot.png" alt="RecBai Screenshot" width="540" />
</p>

## Features

- **Pure C++20 & Native Win32 UI:** No Electron or WebView bloat. Dark Mica interface with native Windows 11 DWM rounded corners, horizontal resizing, and full Per-Monitor DPI v2 scaling for dual-monitor setups.
- **Zero-Copy Direct3D 11 Capture:**
  - **Entire Screen (Multi-Monitor):** DXGI Desktop Duplication with a built-in Display Picker for primary and secondary monitors, pure-GPU alpha-blended cursor compositing, and idle cursor-only frame throttling.
  - **Active Game (Auto):** Automatically tracks borderless/windowed games via Windows.Graphics.Capture (WGC) and switches to DXGI Desktop Duplication for exclusive fullscreen.
  - **Specific Window:** Captures any selected window via WGC with clean content-size cropping.
- **Direct Hardware GPU Encoding (HEVC, H.264, AV1):**
  - **NVIDIA NVENC:** 2-slot async bitstream ring with Win32 completion events, zero-copy D3D11 on desktops, pipelined 2-slot cross-GPU staging on Optimus laptops, adaptive P3/P4/P5 presets, single-pass CQP, Spatial AQ, and RTX 40/50 AV1.
  - **AMD AMF:** Pre-allocated 8-surface DX11 ring pool, adaptive 120–165 FPS low-latency speed presets, VBAQ, 4-ref frames, and RX 7000/9000 AV1.
  - **Intel QSV / Media Foundation MFT:** Hardware MFT fallback with adapter LUID matching.
  - **Header GPU Switcher:** Click the GPU pill in the header to switch encoder GPUs on multi-GPU / hybrid laptops.
- **Instant Replay Buffer (Clip Mode):** Buffer the last `15s`, `30s`, or `60s` of compressed video and audio in RAM with zero disk wear, then press `F10` (or click **Save Clip**) to save an instant MP4/MKV clip.
- **Click-Through In-Game Status Overlay:** Optional top-right status badge (`REC`, `REPLAY`, or `PAUSED`) using `WDA_EXCLUDEFROMCAPTURE` so it stays visible while gaming without appearing in your recordings.
- **30 to 165 FPS Support:** Select `30`, `48`, `60`, `75`, `90`, `120`, `144`, or `165` FPS with 1 ms recording timer resolution and VSync-aware pacing.
- **Compact High-Quality Output:**
  - Bandicam-style 10%–100% quality slider (default `80%` / `QP 21`) with closed-GOP IDR intervals and `+faststart` MP4 or Opus MKV.
  - **Auto-Stop Presets:** Time limits (`30s`–`120s`) and Discord file-size targets (`20 MB`, `25 MB`, `50 MB`, `100 MB`, `1 GB`).
  - **One-Click Copy:** Copy the last saved recording or replay clip directly to the Windows clipboard (`Ctrl+V` into Discord or Explorer).
- **Per-App Audio Capture & Clean Mic DSP:**
  - Optional **Game Audio Only (Per-App)** uses Windows 10/11 WASAPI Process Loopback to record only the active game and exclude Discord or browser sounds (with automatic system loopback fallback).
  - Real-time system + microphone mixer with independent volume sliders (`0%`–`150%`), live VU meters, and built-in **Clean Mic** noise gate, auto-leveler, and soft limiter.
- **Reliable Global Hotkeys:** Defaults to `F11` (Start/Stop), `F12` (Pause/Resume), and `F10` (Save Replay Clip) with `MOD_NOREPEAT` and a low-level keyboard hook fallback. Click any hotkey button in **More** to rebind.
- **Built-In GitHub Auto-Updater & What's New:** Checks GitHub Releases automatically on launch or manually via the header **Update** button (with a live mini download progress bar), and displays an auto-sized **What's New** popup after each update.

## Quick Start

1. Download the latest `RecBai-win64.zip` from [GitHub Releases](https://github.com/leebayouk/RecBai/releases/latest).
2. Extract to any folder and run `RecBai.exe`.
3. Press `F11` to start/stop recording, `F12` to pause/resume, and `F10` to save an Instant Replay clip. Videos save automatically to `Videos\RecBai`.

## System Requirements

- Windows 10 (2004+ recommended for Per-App Audio) or Windows 11 (x64)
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

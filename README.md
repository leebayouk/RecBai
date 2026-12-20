<div align="center">

# RecBai

**Ultra-lightweight native Windows 10/11 screen & game recorder built in C++20, Pure Win32, Direct2D 1.1, and Direct3D 11.**

Zero-copy GPU capture, tiny razor-sharp recordings, 0% idle CPU overhead, and a modern Fluent Dark Mica studio — with zero Electron or WebView bloat.

[![Latest Release](https://img.shields.io/github/v/release/leebayouk/RecBai?style=for-the-badge&color=3b82f6)](https://github.com/leebayouk/RecBai/releases/latest)
[![Platform](https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0f172a?style=for-the-badge&logo=windows&logoColor=60a5fa)](https://github.com/leebayouk/RecBai/releases/latest)
[![C++20](https://img.shields.io/badge/C%2B%2B20-Direct2D%20%7C%20D3D11-8b5cf6?style=for-the-badge)](CMakeLists.txt)
[![Downloads](https://img.shields.io/github/downloads/leebayouk/RecBai/total?style=for-the-badge&color=10b981)](https://github.com/leebayouk/RecBai/releases)

<br />

<img src="assets/screenshot.png" alt="RecBai v2.4 Minimal Direct2D Studio" width="840" />

</div>

---

## Why RecBai?

- **Pure Native Performance:** Written from scratch in C++20 + Direct2D 1.1 / DirectWrite / D3D11 with DXGI flip-model presentation, Per-Monitor DPI v2 scaling, and native Windows 11 Mica Alt rounded corners.
- **Zero-Copy GPU Pipeline:** Frames stay in VRAM from capture to BGRA→NV12 hardware conversion to NVENC/AMF encoding, keeping gameplay frametimes flat even at **144–165 FPS**.
- **Built-In Studio Tools:** Browse recordings with thumbnails and live search in **Clips**, then cut start/end downtime in under a second using the native Direct2D **Review & Trim Studio** with audio waveform and lossless FFmpeg stream copy.

---

## Key Features

### Fluent Direct2D Studio UI
- **Top Transport & Segmented Tabs:** Always-accessible top transport capsule (live timer, `REC`/`Stop`, `Pause`) and segmented **Record**, **Clips**, and **Settings** tabs (`Ctrl+1`, `Ctrl+2`, `Ctrl+3`) with live drive free-space monitoring.
- **Custom Direct2D Controls:** GPU-rendered sliders, segmented LED VU meters, toggle switches, borderless Fluent dropdowns, and full keyboard focus navigation (`Tab`, `Space`/`Enter`, `Left`/`Right`).
- **On-Demand Live Confidence Preview:** Toggle on while idle to verify your capture target at 15 FPS — works across **multi-monitor and cross-GPU (Optimus)** displays and automatically pauses the moment recording starts or the window minimizes.

### Direct3D 11 Capture & Hardware GPU Encoding

| Encoder | Backend & Highlights | Codecs |
| :--- | :--- | :--- |
| **NVIDIA NVENC** | 2-slot async bitstream ring with Win32 events, zero-copy D3D11 + Optimus `IDXGIKeyedMutex` shared-handle transfer, adaptive P3/P4/P5 presets, Spatial AQ | **HEVC, H.264, AV1** (RTX 40/50) |
| **AMD AMF** | Pre-allocated 8-surface DX11 ring pool, adaptive 120–165 FPS low-latency presets, VBAQ | **HEVC, H.264, AV1** (RX 7000/9000) |
| **Intel QSV / MFT** | Hardware Media Foundation MFT with automatic DXGI adapter LUID matching | **HEVC, H.264, AV1** |

- **Three Capture Modes:** **Entire Screen** (multi-monitor picker + GPU cursor blending), **Active Game** (auto-tracks borderless/windowed via WGC and exclusive fullscreen via DXGI), and **Specific Window** (WGC with Windows 11 dirty-region tracking).
- **30 to 165 FPS:** One-click FPS pills (`30`, `48`, `60`, `75`, `90`, `120`, `144`, `165`), 10%–100% quality slider (default `80% / QP 21`), `+faststart` **MP4** or crash-safe **MKV**, and **Auto-Stop** presets (time limits or Discord file sizes from `20 MB` to `1 GB`).
- **Header GPU Switcher:** Click the GPU pill in the header to toggle encoder GPUs on multi-GPU or hybrid laptops.

### Low-Latency Audio Mixer & Clean Mic DSP
- **10 ms WASAPI Capture:** Hardware QPC timestamps for tight rhythm-game A/V sync, independent `0%–150%` Game & Mic volume sliders, and live segmented LED VU meters.
- **Tunable Clean Mic & Boost:** 3-step noise gate + auto-leveler (`Off`, `Light`, `Strong`) plus `+0 / +6 / +12 dB` mic pre-boost with soft limiting so quiet laptop microphones stay crisp without clipping.

### Clips Library & Direct2D Review & Trim Studio
- **Clips Library:** Async 16:9 video thumbnails, duration badges, instant case-insensitive search filtering, and one-click **Play**, **Trim**, or **Delete**.
- **Direct2D Review & Trim Studio:** Dual-thumb Start/End range timeline, async audio amplitude waveform bars, 15 FPS in-window playback, inline renaming, and lossless FFmpeg stream-copy trimming that replaces the original cleanly.
- **Click-Through In-Game Overlay:** Compact top-right `REC` / `PAUSED` badge using `WDA_EXCLUDEFROMCAPTURE` so you see your status without it ever appearing in your video.

---

## Keyboard Shortcuts

| Shortcut | Action |
| :--- | :--- |
| `F11` | Start / Stop Recording *(global, rebindable in Settings)* |
| `F12` | Pause / Resume Recording *(global, rebindable in Settings)* |
| `Ctrl + 1 / 2 / 3` | Switch between **Record**, **Clips**, and **Settings** tabs |
| `Tab` / `Shift + Tab` | Move keyboard focus ring across controls |
| `Space` / `Enter` | Activate focused control *(or Play/Pause inside Trim Studio)* |
| `Left` / `Right` | Step focused Quality or Volume slider by 5% |

---

## Quick Start

1. Download **`RecBai-win64.zip`** from [**GitHub Releases**](https://github.com/leebayouk/RecBai/releases/latest).
2. Extract to any folder and launch **`RecBai.exe`**.
3. Press **`F11`** to start/stop recording and **`F12`** to pause/resume. Clips save automatically to `Videos\RecBai` (customizable via the native folder picker).
4. RecBai checks GitHub Releases automatically and updates itself with a live header progress bar.

---

## System Requirements

- **OS:** Windows 10 (1903+) or Windows 11 (64-bit)
- **GPU:** Direct3D 11 GPU with hardware video encoder (NVIDIA NVENC, AMD VCE/VCN, or Intel Quick Sync)

---

## Building from Source

Requires Visual Studio 2022 (MSVC x64), CMake 3.24+, FFmpeg dev libraries, AMD AMF headers, and NVIDIA Video Codec SDK headers (automated in [`.github/workflows/release.yml`](.github/workflows/release.yml)):

```powershell
cmake -S . -B build -A x64 `
  -DFR_USE_FFMPEG=ON `
  -DCMAKE_PREFIX_PATH="path/to/ffmpeg" `
  -DAMF_SDK_DIR="path/to/AMF/amf/public/include" `
  -DNVENC_SDK_DIR="path/to/nv-codec-headers/include/ffnvcodec"
cmake --build build --config Release --parallel
```

---

## Changelog

See [CHANGELOG.md](CHANGELOG.md) for the complete version history.

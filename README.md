<div align="center">

# RecBai

**Lightweight native Windows 10/11 screen recorder, game capture, and live streaming studio built in C++20, Win32, Direct2D 1.1, and Direct3D 11.**

Zero-copy GPU capture, strict CBR RTMPS live streaming, instant replay buffer, and a compact dark Direct2D studio with zero Electron or WebView overhead.

[![Latest Release](https://img.shields.io/github/v/release/leebayouk/RecBai?style=for-the-badge&color=3b82f6)](https://github.com/leebayouk/RecBai/releases/latest)
[![Platform](https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-0f172a?style=for-the-badge&logo=windows&logoColor=60a5fa)](https://github.com/leebayouk/RecBai/releases/latest)
[![C++20](https://img.shields.io/badge/C%2B%2B20-Direct2D%20%7C%20D3D11-8b5cf6?style=for-the-badge)](CMakeLists.txt)
[![Downloads](https://img.shields.io/github/downloads/leebayouk/RecBai/total?style=for-the-badge&color=10b981)](https://github.com/leebayouk/RecBai/releases)

<br />

<table>
  <tr>
    <td align="center" style="padding: 10px;">
      <img src="docs/preview.png" alt="RecBai v2.15.2 Direct2D Studio Preview" width="880" />
    </td>
  </tr>
</table>

<sub>Two-column Direct2D 1.1 studio with 60 FPS VSync UI, Live + Rec mode switching, inline WASAPI mixer, and Clips library.</sub>

</div>

---

## Why RecBai?

- **Pure Native C++20:** Built from scratch with Win32, Direct2D 1.1, DirectWrite, and Direct3D 11. Uses DXGI flip-model presentation, Per-Monitor DPI v2 scaling, and rounded dark charcoal styling with near-zero idle CPU usage.
- **Zero-Copy GPU Pipeline:** Frames stay in VRAM from DXGI/WGC capture through single-pass `ID3D11VideoProcessor` scaling and BGRA-to-NV12 conversion directly into NVENC or AMD AMF, keeping game frametimes steady up to **165 FPS**.
- **Anti-Cheat Safe:** Injection-free capture via DXGI Desktop Duplication and Windows Graphics Capture (WGC), with an optional click-through status overlay hidden from capture via `WDA_EXCLUDEFROMCAPTURE`.
- **Built-In Live & Post-Production Tools:** Stream over RTMPS, save rolling RAM instant replays (`F9`), browse recordings in **Clips**, and cut start/end footage losslessly in **Trim Studio** without leaving the app.

---

## Key Features

### Live Streaming (Facebook Live & Custom RTMPS)
- **Go Live & Live + Rec:** Stream directly to Facebook Live (`rtmps://`) or any custom RTMP/RTMPS endpoint, or stream and record locally at the same time from a single zero-copy encode pass.
- **Dedicated Stream FPS & Resolution:** Independent **30 fps / 60 fps** toggle and resolution picker (`1080p`, `936p`, `720p`, or `Native`) in `Settings -> Stream` so local recording settings never change your live stream.
- **Strict CBR & Stable Delivery:** 2-second keyframe GOP, strict HRD CBR with tight 0.5s VBV buffer, 512 KB TCP send buffer, 100 ms FLV interleave pacing, **Auto-ABR Dynamic Bitrate**, and automatic reconnect.
- **Built-In Server Test & BRB Screen:** Test your ingest server speed directly inside RecBai, apply the suggested bitrate/resolution/FPS with one click, and show a custom **Be Right Back** image when stepping away.

### Direct3D 11 Capture & Hardware Encoding

| Encoder | Backend & Highlights | Codecs |
| :--- | :--- | :--- |
| **NVIDIA NVENC** | 2-slot async bitstream ring, zero-copy D3D11 + Optimus shared-handle transfer, Spatial AQ | **HEVC, H.264, AV1** (RTX 40/50) |
| **AMD AMF** | Pre-allocated 8-surface DX11 ring pool, low-latency 60–165 FPS presets, strict HRD 0.5s VBV CBR | **HEVC, H.264, AV1** (RX 7000/9000) |
| **Intel QSV / MFT** | Hardware Media Foundation MFT with automatic DXGI adapter LUID matching | **HEVC, H.264, AV1** |
| **CPU x264 (Optional)** | Pipelined `libx264` software fallback with half-core thread cap so games stay responsive | **H.264** |

- **Three Capture Modes:** **Active Game** (auto-tracks fullscreen and windowed games with GPU cropping), **Entire Screen** (multi-monitor picker + GPU cursor blending), and **Specific Window** (WGC).
- **30 to 165 FPS Local Recording:** One-click FPS pills (`30`, `48`, `60`, `75`, `90`, `120`, `144`, `165`), 10%–100% quality slider, crash-safe fragmented **MP4** or **MKV**, and **Auto-Stop** timers or Discord file-size caps (`20 MB` to `1 GB`).
- **Instant Replay Buffer:** Zero-copy rolling RAM buffer (`15s`–`120s`) that saves your last highlight on demand (`F9`).

### Low-Latency Audio Mixer & Clean Mic DSP
- **10 ms WASAPI Capture:** Hardware QPC timestamps, independent `0%`–`150%` Game and Mic sliders, live segmented LED VU meters, and `-250 ms` to `+250 ms` audio sync offset.
- **Clean Mic, Ducking & Separate Tracks:** 3-level noise gate + auto-leveler (`Off`, `Light`, `Strong`), `+0 / +6 / +12 dB` mic boost, Push-to-Talk, gentle `-5 dB` game audio ducking on live streams, and optional multi-track recording (Mixed + Game + Mic).

### Clips Library & Direct2D Trim Studio
- **Clips Library:** Async 16:9 thumbnails, duration badges, instant search and sorting, and one-click **Play**, **Trim**, or **Delete**.
- **Lossless Trim Studio:** Dual-thumb range timeline, audio waveform bars, inline renaming, and fast FFmpeg stream-copy trimming with zero re-encoding quality loss.

---

## Keyboard Shortcuts

| Shortcut | Action |
| :--- | :--- |
| `F11` | Start / Stop Recording or Live Stream *(global, rebindable)* |
| `F12` | Pause / Resume Recording *(global, rebindable)* |
| `F10` | Mute / Unmute Microphone or Push-to-Talk *(global, rebindable)* |
| `F9` | Save Instant Replay Clip *(global, rebindable)* |
| `Ctrl + 1 / 2 / 3` | Switch between **Record**, **Clips**, and **Settings** tabs |
| `Tab` / `Shift + Tab` | Move keyboard focus across controls |
| `Space` / `Enter` | Activate focused control *(or Play/Pause in Trim Studio)* |
| `Left` / `Right` | Step focused Quality or Volume slider by 5% |

---

## Quick Start

1. Download **`RecBai-win64.zip`** from [**GitHub Releases**](https://github.com/leebayouk/RecBai/releases/latest).
2. Extract to any folder and launch **`RecBai.exe`**.
3. Pick **Record**, **Go Live**, or **Live+Rec** on the home dashboard and press **`F11`** to start.
4. Local clips save automatically to `Videos\RecBai` (customizable in Settings). RecBai checks GitHub Releases automatically and updates in place with a header progress bar.

---

## System Requirements

- **OS:** Windows 10 (1903+) or Windows 11 (64-bit)
- **GPU:** Direct3D 11 GPU with hardware video encoder (NVIDIA NVENC, AMD VCE/VCN, or Intel Quick Sync)

---

## Building from Source

Requires Visual Studio 2022/2026 (MSVC x64), CMake 3.24+, FFmpeg dev libraries, AMD AMF headers, and NVIDIA Video Codec SDK headers (automated in [`.github/workflows/release.yml`](.github/workflows/release.yml)):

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

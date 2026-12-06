<div align="center">

# RecBai

### Sharp Recordings. Tiny Files. Zero Lag.

**An ultra-lightweight native Windows 10/11 screen & game recorder powered directly by your GPU.**

![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20(x64)-0078D6?style=flat-square&logo=windows)
![Language](https://img.shields.io/badge/Built%20With-C%2B%2B20%20%26%20Win32-68217A?style=flat-square)
![GPU](https://img.shields.io/badge/GPU-AMD%20AMF%20%7C%20NVIDIA%20NVENC-10B981?style=flat-square)
![License](https://img.shields.io/badge/License-MIT-3B82F6?style=flat-square)
![Release](https://img.shields.io/github/v/release/leebayouk/RecBai?style=flat-square&label=Latest%20Release&color=8B5CF6)

[Download Latest Release](../../releases/latest) · [Quick Start](#quick-start) · [Features](#features) · [Build from Source](#building-from-source)

<br>

<img src="assets/preview.png" alt="RecBai Dark Mica UI Preview" width="540">

</div>

> **Latest Release — [v1.0.29](../../releases/latest):**
> Restores ultra-small **Constant QP (CQP) + True VFR Idle Saving** (tiny files while browsing/idle, full sharpness in games), plus **pre-allocated AMF surface pooling**, **pure-GPU D3D11 shader cursor compositing**, **cached GPU input views**, **10-Bit HEVC (`P010`)**, **Split Audio (MKV)**, **Audio Output & Mic device pickers**, **one-click Copy Clip** for Discord, **red/amber tray status badges**, and **custom click-to-bind hotkeys** (`F11` / `F12` defaults).

---

## Why RecBai?

Most screen recorders are bloated, confusing to configure, or drop your game FPS. **RecBai** is built from scratch in pure **C++20 & Native Win32** (no Electron, no WebView, no heavy frameworks) so you can open it, click **Start Recording**, and get crisp, tiny videos with practically zero performance impact.

- **Crisp Quality, Tiny File Sizes** — Defaults to **80% Quality • HEVC • MP4** with **Constant QP (CQP)**, **True VFR idle skipping**, **4 reference frames**, **full quarter-pixel motion search**, and **VBAQ**—so static/browsing screens take almost zero space while games stay razor sharp.
- **0% Idle CPU & Zero-Copy GPU Pipeline** — Frames stay in GPU VRAM with pre-allocated AMF surface pools, cached video processor views, and pure-GPU cursor blending so games stay rock-solid.
- **Beginner-Friendly by Default** — Clean one-click layout with an intuitive **10%–100% Quality** slider (independently decoupled from Size & FPS), one-click **Copy** for Discord, and an expandable **More ▾** panel.
- **Instant, Glitch-Free Seeking** — Standard `+faststart` MP4 files with 4-second closed-GOP IDR keyframes play and scrub smoothly in Windows Media Player, VLC, Discord, CapCut, and Premiere.

---

## Features

| Feature | What It Does |
| :--- | :--- |
| **3 Capture Modes** | **Entire Screen**, **Active Game (Auto)** (no game injection), and **Specific Window**—with pure-GPU shader cursor compositing. |
| **Direct GPU Encoding** | Hardware **AMD AMF** (CQP + VBAQ + 4 Reference Frames + Auto B-Frames + optional 10-Bit HEVC), **NVIDIA NVENC** (Spatial + Temporal AQ + 10-Bit HEVC), and Windows Hardware MFT supporting **HEVC**, **H.264**, and **AV1**. |
| **Flexible Resolution & FPS** | Capture at **Native**, **1080p**, **900p Tiny**, **720p**, or **480p** across **30 / 48 / 60 / 75 / 90 / 120 FPS**. |
| **Audio Mixer, Device Pickers & Split MKV** | Choose any Windows **Output** & **Mic** device, record `96k` AAC (MP4) or compact **Opus** (MKV) with optional **Split Audio (MKV)** (Game Track 1 + Mic Track 2), live **0–150%** volume sliders, real-time VU meters, and **Clean Mic** DSP. |
| **Custom Hotkeys & One-Click Copy** | Click **Rec Key** or **Pause Key** in **More ▾** to bind any key or `Ctrl`/`Alt`/`Shift` combo (defaults: **`F11`** / **`F12`**), and click **Copy** after recording to paste straight into Discord (`Ctrl+V`). |
| **Auto-Stop Limits** | Automatically stop recording by time (**30 / 60 / 90 / 120 sec**) or Discord file size (**20 MB / 25 MB / 50 MB / 100 MB / 1 GB**). |
| **Modern Dark Mica UI** | Sleek rounded dark window on Windows 10 & 11, red/amber tray status icon, silent-to-recording chimes, **Hide on Record**, **Start with Windows**, and silent GitHub auto-updates. |

---

## Quick Start

1. Download **`RecBai-win64.zip`** from the **[Latest Release](../../releases/latest)** page.
2. Extract the folder anywhere and double-click **`RecBai.exe`**.
3. Click **● Start Recording** (or press **`F11`**).
4. Click **Copy** to paste your clip directly into Discord (`Ctrl+V`), or **Videos** to open **`Videos\RecBai`**.

### Default Hotkeys *(click to bind any custom key or combo in More ▾)*

| Action | Default Key |
| :--- | :--- |
| **Start / Stop Recording** | `F11` |
| **Pause / Resume** | `F12` |

---

## Building from Source

- **GitHub Actions (Recommended):** Push a version tag (e.g. `v1.0.29`) and `.github/workflows/release.yml` automatically compiles `RecBai.exe` with FFmpeg + AMD AMF and publishes `RecBai-win64.zip`.
- **Local Build (Windows 10/11 x64 + Visual Studio + CMake + vcpkg):** Run **`build.bat`** or configure with `-DFR_USE_FFMPEG=ON`.

---

## License

Released under the **[MIT License](LICENSE)**.

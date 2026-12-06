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

> **Latest Release — [v1.0.20](../../releases/latest):**
> Features locked **60 FPS** GPU encoding, silent-to-recording start/stop chimes, built-in **Clean Mic** (noise gate + auto-leveler), **Auto-Stop** time & Discord file-size limits (`10 MB` / `25 MB`), default **80% Quality • HEVC • MP4** with instant `+faststart` seeking, full DXGI cursor capture, and a clickable **About RecBai** logo.

---

## Why RecBai?

Most screen recorders are bloated, confusing to configure, or drop your game FPS. **RecBai** is built from scratch in pure **C++20 & Native Win32** (no Electron, no WebView, no heavy frameworks) so you can open it, click **Start Recording**, and get crisp, small videos with practically zero performance impact.

- **Crisp Quality, Small File Sizes** — Defaults to **80% Quality • HEVC • MP4** for sharp text and smooth gameplay at roughly half the file size of typical recorders.
- **0% Idle CPU & Zero-Copy GPU Pipeline** — Frames stay in GPU VRAM from capture to encode, so your CPU and games stay fast.
- **Beginner-Friendly by Default** — Clean one-click layout with an intuitive **10%–100% Quality** slider, plus an expandable **More ▾** panel when you want extra control.
- **Instant, Glitch-Free Seeking** — Standard `+faststart` MP4 files with 2-second closed-GOP keyframes play and scrub smoothly in Windows Media Player, VLC, Discord, CapCut, and Premiere.

---

## Features

| Feature | What It Does |
| :--- | :--- |
| **3 Capture Modes** | **Entire Screen**, **Active Game (Auto)** (no game injection), and **Specific Window**—with smooth hardware cursor capture. |
| **Direct GPU Encoding** | Hardware **AMD AMF** (High Motion Quality Boost + VBAQ), **NVIDIA NVENC** (Spatial + Temporal AQ), and Windows Hardware MFT supporting **HEVC**, **H.264**, and **AV1**. |
| **Clean Mic & Audio Mixer** | Record Game Audio + Microphone together with live **0–150%** volume sliders, real-time VU meters, and built-in **Clean Mic** (noise gate + auto-leveler to cut fan hum and keyboard clicks). |
| **Auto-Stop Limits** | Automatically stop recording by time (**5 / 15 / 30 / 60 min**) or file size (**10 MB / 25 MB Discord / 100 MB**). |
| **Modern Dark Mica UI** | Sleek rounded dark window on Windows 10 & 11, audible start/stop chimes, **Hide on Record**, **Start with Windows** tray mode, and silent background GitHub auto-updates. |

---

## Quick Start

1. Download **`RecBai-win64.zip`** from the **[Latest Release](../../releases/latest)** page.
2. Extract the folder anywhere and double-click **`RecBai.exe`**.
3. Click **● Start Recording** (or press **`F9`**).
4. Click **Videos** anytime to open your saved recordings in **`Videos\RecBai`**.

### Default Hotkeys *(customizable `F6–F12` in More ▾)*

| Action | Default Key |
| :--- | :--- |
| **Start / Stop Recording** | `F9` |
| **Pause / Resume** | `F10` |

---

## Building from Source

- **GitHub Actions (Recommended):** Push a version tag (e.g. `v1.0.20`) and `.github/workflows/release.yml` automatically compiles `RecBai.exe` with FFmpeg + AMD AMF and publishes `RecBai-win64.zip`.
- **Local Build (Windows 10/11 x64 + Visual Studio + CMake + vcpkg):** Run **`build.bat`** or configure with `-DFR_USE_FFMPEG=ON`.

---

## License & Credits

Released under the **[MIT License](LICENSE)**.  
Created together by **leebayouk** *(Creator, Vision & Hardware Testing)* and **Gemini** *(Co-Developer & Systems Architecture)*.

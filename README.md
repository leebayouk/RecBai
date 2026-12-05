# RecBai

**Ultra-lightweight zero-copy GPU screen & game recorder for Windows 10/11 (NVIDIA & AMD).**

Built in native **C++20** with a tiny Win32 UI, **no Electron**, **no live preview GPU tax**, and a **100% GPU VRAM pipeline** (`DXGI / WGC` → `ID3D11VideoProcessor` → `AMD AMF / NVIDIA NVENC / Hardware MFT` → async `FFmpeg` MKV/MP4 muxer).

---

## Highlights

| Feature | How RecBai Does It |
| :--- | :--- |
| **3 Capture Modes** | **Fullscreen** (`IDXGIOutputDuplication`), **Window Capture** (`Windows.Graphics.Capture`), and **Game Capture** (auto-switches between WGC borderless and DXGI exclusive fullscreen—no process injection) |
| **Zero-Copy GPU Pipeline** | Hardware BGRA → NV12 conversion & downscaling (`Native`, `1080p`, `720p`) on `ID3D11VideoProcessor` straight into **AMD AMF** or **NVIDIA NVENC** |
| **Instant Replay Buffer** | Rolling **30s / 60s / 120s** compressed RAM buffer with optional **Replay Only** mode (zero continuous SSD wear) |
| **Crash-Safe Recording** | Muxes into **MKV** or **fragmented MP4** with synced **WASAPI AAC** system audio so crashes never corrupt files |
| **Pause & Resume** | Seamless pause/resume with zero timestamp gaps or audio drift |
| **Auto-Updates** | Checks GitHub Releases automatically on startup, verifies `RecBai-win64.zip`, and self-updates cleanly |

---

## Quick Start

1. Download **`RecBai-win64.zip`** from the **[Releases](../../releases)** page.
2. Extract all files into a folder and double-click **`RecBai.exe`**.
3. Recordings save automatically to **`Videos\RecBai`** (click **Folder** anytime to open it).

### Default Hotkeys *(customizable `F6–F12` in the UI)*
| Action | Default Key |
| :--- | :--- |
| **Start / Stop Recording** | `F9` |
| **Pause / Resume** | `F10` |
| **Save Instant Replay Clip** | `F8` |

---

## Building from Source (Windows 10/11 x64)

### Cloud Build via GitHub Actions *(recommended)*
Push a version tag (e.g. `v1.0.4`) and `.github/workflows/release.yml` automatically compiles `RecBai.exe` with **FFmpeg** + **AMD AMF SDK** and publishes `RecBai-win64.zip` to Releases.

### Local Build (Visual Studio + CMake)
```powershell
# Minimal local build (built-in Media Foundation hardware MFT)
.\build.bat

# Full local build with FFmpeg (MKV / MP4 + AAC audio)
.\build.bat -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows -DFR_USE_FFMPEG=ON
```

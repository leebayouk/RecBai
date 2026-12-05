# RecBai

**Ultra-lightweight zero-copy GPU screen & game recorder for Windows 10/11 (NVIDIA & AMD).**

Built in native **C++20** with a sleek **Dark Mica** Win32 interface, **no Electron**, **no live preview GPU tax**, and a **100% GPU VRAM pipeline** (`DXGI / WGC` → `ID3D11VideoProcessor` → `AMD AMF / NVIDIA NVENC / Hardware MFT` → event-driven `FFmpeg` MKV/MP4 muxer).

---

## Highlights

| Feature | How RecBai Does It |
| :--- | :--- |
| **Beginner & Advanced Modes** | Opens in clean one-click **Simple Mode** (Capture Mode, Video Quality `Low–Ultra`, Format `MKV/MP4`, Audio Quality, Mic + live Volume Sliders) with an expandable **Advanced ▾** panel |
| **3 Capture Modes** | **Fullscreen** (`IDXGIOutputDuplication`), **Window Capture** (`Windows.Graphics.Capture`), and **Game Capture** (auto-switches between WGC borderless and DXGI exclusive fullscreen—no process injection) |
| **Zero-Copy GPU Video** | Hardware BGRA → NV12 conversion & scaling (`Native / 1080p / 720p / 480p`) with BT.709 color tags, **AMD AMF Balanced + VBAQ** adaptive quantization, and **NVIDIA NVENC** |
| **Game Audio + Microphone** | Event-driven **WASAPI** system loopback + microphone real-time mixer with live **0–150%** volume sliders and selectable **64–256 kbps** AAC quality |
| **Instant Replay Buffer** | Rolling **30s / 60s / 120s** RAM ring buffer with optional **Replay Only** mode (zero continuous SSD wear) |
| **Tray & Startup Ready** | Optional **Minimize on Rec**, **Start with Windows** (`--minimized` tray mode), Pause/Resume, and silent background GitHub auto-updates |

---

## Quick Start

1. Download **`RecBai-win64.zip`** from the **[Releases](../../releases)** page.
2. Extract all files into a folder and double-click **`RecBai.exe`**.
3. Pick **Video Quality**, **Format** (`MKV` or `MP4`), and **Audio**, then press **`F9`** or click **Start Recording**.
4. Recordings save automatically to **`Videos\RecBai`** (click **Folder** anytime to open it).

### Default Hotkeys *(customizable `F6–F12` in Advanced)*
| Action | Default Key |
| :--- | :--- |
| **Start / Stop Recording** | `F9` |
| **Pause / Resume** | `F10` |
| **Save Instant Replay Clip** | `F8` |

---

## Building from Source (Windows 10/11 x64)
- **GitHub Actions:** Push a tag (e.g. `v1.0.6`) and `.github/workflows/release.yml` builds `RecBai.exe` with FFmpeg + AMD AMF and publishes `RecBai-win64.zip` automatically.
- **Local Visual Studio + CMake:** Double-click **`build.bat`** (or pass `-DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows -DFR_USE_FFMPEG=ON`).

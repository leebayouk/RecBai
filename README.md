# RecBai — Ultra-Lightweight Native Win32 GPU Recorder (NVIDIA / AMD)

A minimal, performance-first Windows 10/11 screen and game recorder with a tiny native Win32 UI, zero-copy Direct3D 11 hardware encoding, and built-in GitHub Releases auto-updating.

## Features
- **3 Capture Modes:** Fullscreen (`IDXGIOutputDuplication`), Game Capture (auto-switching WGC + DXGI exclusive fullscreen without process injection), and Window Capture (`Windows.Graphics.Capture`).
- **Zero-Copy Hardware Encoding (NVIDIA & AMD):** Built-in Direct3D 11 Media Foundation hardware MFT (NVIDIA NVENC & AMD VCN), plus direct AMD AMF SDK in CI and optional direct NVIDIA NVENC SDK.
- **FFmpeg MKV / Fragmented MP4 + AAC System Audio:** Crash-safe recordings with event-driven WASAPI loopback audio.
- **Automatic GitHub Updater:** Automatically checks your repo's latest GitHub Release on startup (and via the **Check Update** button), downloads `RecBai-win64.zip`, verifies the archive, swaps in the new `RecBai.exe` + DLLs once you're not recording, and relaunches automatically.

## Cloud Build & Release on Your GitHub
Push this folder to your GitHub repo and push a version tag (e.g. `v1.0.0`):
```powershell
git init -b main
git add .
git commit -m "Initial RecBai v1.0.0"
git remote add origin https://github.com/YOUR_USERNAME/RecBai.git
git push -u origin main
git tag v1.0.0
git push origin v1.0.0
```
GitHub Actions automatically bakes your exact `username/repo` and release version into `RecBai.exe`, compiles with FFmpeg + AMD AMF, and publishes `RecBai-win64.zip` under **Releases**. Whenever you push a new tag (like `v1.0.1`), existing installations of `RecBai.exe` will download and install it automatically.

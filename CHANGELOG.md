# Changelog

## v1.0.45
- Auto-sized the **What's New** popup height to fit the release notes cleanly without empty space.

## v1.0.44
- Removed the unused **10-Bit HEVC** and **Split Audio (MKV)** options from the More panel and tightened the panel height.

## v1.0.43
- Added a live mini progress bar beside the **Update** button in the header while downloading and installing updates.
- Updated the **What's New** popup to show only the 2 most recent updates so entries never clip at the bottom.
- Restored the app screenshot in `README.md`.

## v1.0.42
- Added built-in **What's New** popup window that displays automatically once after updating to a new version (and anytime via Logo -> About -> What's New).
- Persisted `LastSeenVersion` in `recbai.ini` to track update notifications.
- Updated in-app About descriptions, `README.md`, `CHANGELOG.md`, `CMakeLists.txt`, `vcpkg.json`, and GitHub Actions release packaging.

## v1.0.41
- **NVIDIA NVENC:** Added full AV1 configuration (RTX 40/50) with BT.709 color tags, proper 0–255 QIndex CQP scaling, AV1 keyframe detection (`IDR`/`I`), HEVC High Tier, and adaptive reference frames (4/2/1).
- **AMD AMF:** Added adaptive 120–165 FPS low-latency speed tuning, full AV1 configuration (RX 7000/9000), and expanded the pre-allocated DX11 surface ring pool from 6 to 8 surfaces.

## v1.0.40
- Added `144` FPS and `165` FPS options to the FPS selector.
- Upgraded NVIDIA NVENC with adaptive P3/P4/P5 presets, single-pass CQP, disabled CUDA lookahead, and a pipelined 2-slot staging ring for Optimus cross-GPU laptops.
- Reduced high-FPS `AcquireFrame` wait timeout to 4 ms at 120+ FPS.

## v1.0.39
- Fixed `F12` Pause hotkey reliability by adding `MOD_NOREPEAT` and a `WH_KEYBOARD_LL` fallback hook for Windows-reserved or occupied hotkeys.

## v1.0.38
- Fixed Windows 11 rounded-corner gray border artifacts by using native DWM corner preference and border color instead of `SetWindowRgn`.
- Added a manual **Update** button in the app header bar.

## v1.0.37
- Fixed NVIDIA NVENC Optimus cross-GPU crash on Stop (`Flush()` EOS handling) and replaced planar NV12 `UpdateSubresource` uploads with spec-compliant staging texture transfers.

## v1.0.36
- Added full Per-Monitor DPI v2 scaling (`WM_DPICHANGED`) for crisp alignment when dragging across dual monitors with different scaling factors.
- Added header GPU toggle pill for switching encoder GPUs on multi-GPU / Optimus laptops.

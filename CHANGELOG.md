# Changelog

## v3.1.1
- **Calibrated Size Estimator & HEVC Storage Efficiency (`src/encode/hardware_advisor.h`, `src/encode/amf_encoder.cpp`, `tests/recbai_tests.cpp`):**
  - Calibrated `EstimateRecordingSize()` to real hardware CQP gameplay bitrates (`HEVC=11,200`, `H.264=15,200`, `AV1=8,800` kbps at 1080p60 QP 21; `fps^0.78`; `2^((21 - qp) / 8.5)`), bringing 1080p90 HEVC QP 29 estimates from `~29 MB/min` to `~58 MB/min`.
  - Upgraded `AmfEncoder` Auto HEVC preset from `BALANCED` to `QUALITY` for 60–90 FPS local recordings to improve motion-vector compression efficiency (~5–10% smaller files at identical QP).
  - Updated **Suite 25** in `tests/recbai_tests.cpp` with the 1080p90 QP 29 calibration check.

## v3.1.0
- **Deep Polish, UI/VRAM Efficiency & Safety Release (`src/app/win32_ui.cpp`, `src/ui/status_overlay.h/.cpp`, `src/ui/d2d_dropdown.h/.cpp`, `src/app/updater.cpp`, `src/util/logger.h`, `src/encode/*`, `src/mux/replay_buffer.h`, `tests/recbai_tests.cpp`):**
  - **Lazy Clip Thumbnail VRAM Upload & Throttled Disk Prune:** `RefreshClipsList()` no longer eagerly uploads up to 96–120 D2D bitmaps on startup or tray restore; `EnsureClipThumbBmp()` uploads only visible clips on demand, and `PruneDiskThumbCache()` is throttled to once per 5 minutes.
  - **Cached DirectWrite Layouts in Overlay & Dropdowns:** Cached `textLayout_` and `muteLayout_` in `StatusOverlay` (eliminating 5–10 COM layout allocations/sec during gameplay) and per-item `itemLayouts_` in `D2dDropdown`.
  - **Settings -> Video Layout Fix:** Resolved the 4-DIP vertical overlap between `Auto-Stop` and the `Save Folder` label on the right column, balancing both bottom info cards cleanly.
  - **Hardened Auto-Updater:** Switched WinHTTP redirects to `WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP` to prevent HTTPS downgrade redirects and added a 5-attempt retry loop with 500 ms backoff around `Expand-Archive`.
  - **Runtime 4 MB Log Rotation:** `LogLine()` now rotates `recbai.log` to `recbai.prev.log` at 4 MB during long sessions.
  - **Encoder Polish:** Added AV1 `ForceNextKeyframe()` support in `AmfEncoder`, added `captureContext_->Flush()` DMA kick on the Optimus staging fallback in `NvencEncoder`, and added contiguous single-`memcpy` NV12 plane fast paths in `CpuSoftwareEncoder` and `MfHwEncoder`.
  - **Bounded Audio-Only ReplayBuffer:** `ReplayBuffer::EvictLocked()` now enforces `maxBytes_` on `audio_` even when `video_` is empty.
  - Added **Suite 26** in `tests/recbai_tests.cpp`.

## v3.0.1
- **Live Recording Size Estimator (`src/encode/hardware_advisor.h`, `src/app/win32_ui.cpp`, `tests/recbai_tests.cpp`):**
  - Added `EstimateRecordingSize()` and an **Estimated Size** readout box below the Quality slider in `Settings -> Video` that updates live as you adjust Codec, Size/Resolution, Framerate, Quality (%/QP), or Audio tracks, displaying `~MB / min`, `~Mbps avg`, and `~GB / hr`.
  - Added **Suite 25** in `tests/recbai_tests.cpp` verifying codec, resolution, framerate, QP, and multi-track audio size estimation.

## v3.0.0
- **Deep Performance & Resource Optimization Release (`src/capture/*`, `src/app/recorder_engine.cpp`, `src/audio/audio_mixer.h`, `src/mux/async_writer.h/.cpp`, `src/ui/d2d_renderer.cpp`, `src/app/win32_ui.cpp`, `tests/recbai_tests.cpp`):**
  - **Deferred DXGI Cursor Compositing:** Added `ICaptureSource::PrepareFrameForEncode()` so `DxgiCapture` only runs `GetCursorInfo()`, `CopyResource()`, and the 3D cursor shader on frames that survive FPS decimation.
  - **Active Game Fast Path:** `GameCaptureSource::AcquireFrame()` skips periodic 1.5s `EnumWindows` + `OpenProcess` scans when the tracked game window remains valid and foreground, checking only exclusive-fullscreen transitions.
  - **High-Res BRB Frame Pacing:** Replaced `Sleep(4)` polling in the BRB live-stream loop with `HighResWaitableTimer` (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`) for drift-free 30/60 Hz pacing.
  - **Zero-Alloc WASAPI Mic Path:** Recycled a pre-reserved `micScratchBuf` when mixing mic into system audio (`sysRunning && !wantSepTracks`), eliminating ~100 `std::vector` heap allocations per second on the real-time `Pro Audio` thread.
  - **AudioMixer Hot-Loop Optimization:** Cached `duckAttack_` and `duckRelease_` in `Configure()` (eliminating `std::exp()` per chunk) and replaced per-sample modulo `%` channel calculations with branch-light wrapping counters.
  - **Gated `AsyncWriter` CV Wakeups:** Added `workerSleeping_` with `std::memory_order_seq_cst` Dekker fencing so `PushVideo` and `PushAudio` skip `wakeCv_.notify_one()` while the muxer thread is actively draining.
  - **Complete D3D11 VRAM Trimming:** Called `ImmediateContext()->ClearState()` and `Flush()` prior to `IDXGIDevice3::Trim()` inside `D2dRenderer::SuspendForHidden()`.
  - **Unified Tray Power Savings & Unfocused Idle Pause:** Extracted `HideMainWindowToTray()` so both `MinBtn` and `WM_SIZE(SIZE_MINIMIZED)` apply EcoQoS and `TrimIdleWorkingSet()` when idle; paused unfocused animations and idle 15 FPS live preview on `WM_ACTIVATE(WA_INACTIVE)`.
  - **Adaptive Recording Stats Timer:** Added `UpdateStatsTimerRate()` to step `kStatsTimerId` down from 100 ms to 500 ms whenever the main window is hidden and Push-to-Talk is off, cutting UI-thread wakeups during gameplay by 80%.
  - Added **Suite 24** in `tests/recbai_tests.cpp` verifying cached ducking and modulo-free multi-channel mixing.

## v2.15.2
- **Quick Trim & Trim Studio Audit Fixes (`src/mux/quick_trim.h/.cpp`, `src/ui/trim_studio.h/.cpp`, `tests/recbai_tests.cpp`):**
  - Checked `av_interleaved_write_frame()` and `av_write_trailer()` return codes in `LosslessTrimVideo()` and deleted partial outputs on any error (including `av_packet_alloc()` failure or 0-byte writes) so failed trims never overwrite the original clip.
  - Added `ShouldKeepTrimPacket()` with a `0.25s` DTS reorder grace window so trailing B-frames and interleaved audio inside `[startSec, endSec]` are not prematurely cut off.
  - Fixed `VideoFramePreviewer::SeekAndDecode()` to retain the last valid `AVFrame` across EOF decoder flush so scrubbing to the very end of a clip renders cleanly.
  - Moved `ExtractAudioWaveformPeaks()` in `TrimStudio` onto a dedicated `waveformThread_` joined in `StopPreviewWorker()` so immediate playback never freezes while the waveform scans.
  - Added `PickUniqueCopyStem()` with a timestamp fallback and dropped `MOVEFILE_REPLACE_EXISTING` for `Save Copy` so copying never overwrites an existing file.
  - Added **Suite 23** in `tests/recbai_tests.cpp` covering B-frame trim boundaries and unique copy stem resolution.

## v2.15.1
- **Home Output Mode Switcher Fix (`src/app/win32_ui.cpp`):**
  - Fixed a `switch` fallthrough regression introduced in `v2.14.7` where `HitId::OutModeRecord`, `HitId::OutModeLive`, and `HitId::OutModeLiveRec` fell through into `HitId::StreamFps30`/`HitId::StreamFps60` instead of the `StreamOutMode*` handler.

## v2.15.0
- **Full-Codebase Audit & Polish (`src/app/settings.cpp`, `src/app/recorder_engine.cpp`, `src/mux/async_writer.cpp`, `src/gpu/color_convert.h/.cpp`, `src/encode/amf_encoder.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Fixed `LoadAppSettings()` to load `HotkeySaveReplay` and `HotkeySaveReplayMod` (completing 57/57 `AppSettings` load/save parity).
  - Fixed pause/resume and BRB bitrate telemetry in `RecorderEngine` to always read `priorStreamBytes + streamWriter.BytesWritten()` when `wantStream` is active.
  - Updated `AsyncWriter::AudioTrackState::Flush()` to zero-pad and encode any remaining buffered samples in `PlanarAudioRingBuffer` before sending encoder EOF, eliminating clipped audio endings.
  - Removed ~250 lines of unreachable 3D pixel-shader downscaler code and unused `<d3dcompiler.h>` include from `ColorConverter`.
  - Extracted `AmfEncoder::Cleanup()` so re-initialization and mid-init failures release COM/AMF/DLL handles cleanly, added strict `0.5s` VBV + HRD CBR settings to Stage 2 fallback, and completed non-AMF stub methods.
  - Updated Home dashboard compact pill and expanded stream card to show active `streamFps` (`30` or `60`).

## v2.14.7
- **Dedicated Stream FPS Toggle, Settings Persistence Fix, 0.5s Strict VBV Cap & Accurate Live Telemetry (`src/app/settings.h/.cpp`, `src/app/win32_ui.cpp`, `src/encode/amf_encoder.cpp`, `src/app/recorder_engine.cpp`, `src/encode/cpu_encoder.cpp`):**
  - Added a persisted `StreamFps` (`30` or `60`, default `60`) setting and inline `30 fps` / `60 fps` toggle buttons in `Settings -> Stream` next to `Stream Size`, keeping live streaming FPS completely independent from local recording FPS (`Settings -> Video -> FPS`). Updated `Apply Suggested` to apply `streamFps` without changing local recording FPS.
  - Fixed `LoadAppSettings()` in `src/app/settings.cpp` to restore all saved stream and encoder fields (`OutputMode`, `StreamService`, `StreamBitrateKbps`, `StreamResolution`, `StreamFps`, `DynamicBitrate`, `StreamAudioDucking`, `ReplayBufferEnabled`, `ReplayDurationSec`, `StreamServerUrl`, `StreamKey`, `BrbImagePath`, `EncoderPreset`, `EncoderBackend`) on app startup.
  - Tightened `AmfEncoder` CBR `VBV_BUFFER_SIZE` to `0.5s` (`targetBps / 2`) and `MAX_AU_SIZE` to `3x` average frame size so Polaris VCE cannot stockpile unused bits during static/Alt+Tab screens and dump 20-29 Mbps bursts when motion resumes.
  - Fixed `RecorderEngine` live telemetry in `Live + Rec` mode to measure smoothed bitrate from `streamWriter.BytesWritten()` (RTMPS socket) rather than local MP4 fragment flushes, while keeping the local file size counter accurate.
  - Wrapped FFmpeg includes in `src/encode/cpu_encoder.cpp` with `#pragma warning(disable : 4244)` (matching `async_writer.cpp`) for a clean zero-warning MSVC Release build.

## v2.14.6
- **Max-Bitrate 1080p60 Strict CBR & RTMPS Pacing Fix (`src/encode/amf_encoder.cpp`, `src/encode/cpu_encoder.cpp`, `src/mux/async_writer.cpp`):**
  - Enabled `AMF_VIDEO_ENCODER_ENFORCE_HRD = true`, tightened `AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE` from `1.5x` to `1.0x`, added `AMF_VIDEO_ENCODER_INITIAL_VBV_BUFFER_FULLNESS = 64` and `AMF_VIDEO_ENCODER_MAX_AU_SIZE` (4x average frame size, also updated in `UpdateBitrate`), and disabled `FILLER_DATA_ENABLE` in `AmfEncoder` CBR so Polaris VCE no longer bursts to 14–27 Mbps on 9 Mbps streams.
  - Tightened `CpuSoftwareEncoder` live CBR `rc_buffer_size` to `1.0x` target bitrate.
  - Added `send_buffer_size=524288` (512 KB) to live RTMPS sockets, tightened `max_interleave_delta` from `1,000,000 us` to `100,000 us` (100 ms), and raised `AsyncWriter`'s video dequeue budget (`4` live / `8` local) to eliminate keyframe TCP stalls and 1-second muxing bursts at max bitrate.

## v2.14.5
- **Auto-Encoder GPU Priority & CPU x264 Freeze Fix (`src/encode/hardware_advisor.h`, `src/encode/cpu_encoder.cpp`, `src/app/recorder_engine.cpp`, `tests/recbai_tests.cpp`):**
  - Updated `HardwareAdvisor` so `Auto` always prefers dedicated AMD AMF GPU hardware (~0.25 ms/frame, 0% CPU load) instead of silently switching Polaris GPUs to CPU x264 at `<= 7,000 Kbps` (which caused 10-thread CPU contention during gameplay).
  - Capped manual `CpuSoftwareEncoder` worker threads to `hwThreads / 2` (2 to 6 threads) and kept `RecorderEngine` at `THREAD_PRIORITY_ABOVE_NORMAL` when CPU-encoding so foreground games never freeze.
  - Removed pinned `rc_min_rate` in `CpuSoftwareEncoder` so live ABR bitrate reductions take effect cleanly.

## v2.14.4
- **720p / 936p Gameplay Freeze Fix (`src/gpu/color_convert.cpp`, `src/encode/amf_encoder.cpp`, `src/app/recorder_engine.cpp`):**
  - Bypassed the 16-tap 3D pixel-shader downscaler in `ColorConverter::Convert()` and switched `EnsureProcessor()` to `D3D11_VIDEO_USAGE_PLAYBACK_NORMAL`, letting `ID3D11VideoProcessor::VideoProcessorBlt` handle single-pass hardware scaling + BT.709 BGRA->NV12 conversion with 0% 3D shader contention.
  - Generalized `is1080p60Live` to `isLive60` (`config_.lowLatency && fpsNum >= 60`) in `AmfEncoder` so `720p60` and `936p60` live streams also disable Polaris `VBAQ` compute overhead and use `SPEED` preset on Auto.
  - Reduced `D3DContext::SetGpuThreadPriority` from `+5` to `+1` in `RecorderEngine` so RecBai never preempts or freezes the foreground game's 3D queue.

## v2.14.3
- **Zero-Stutter Pacing & Crisp Sharpness Fix (`src/encode/cpu_encoder.cpp`, `src/encode/amf_encoder.cpp`, `src/encode/hardware_advisor.h`):**
  - Fixed `CpuSoftwareEncoder::EncodeFrame()` missing `ctx_->Flush()` after `CopyResource(writeTex, nv12Texture)`, ensuring the 2-slot async GPU->CPU DMA starts immediately instead of stalling on the next frame's `Map()`.
  - Restored `v2.14.0`'s smooth 1-in/1-out live x264 cadence (`tune=zerolatency`, `max_b_frames=0`, up to 10 threads) to eliminate B-frame/lookahead burst stuttering while adding lightweight perceptual sharpness (`aq-mode=2:psy-rd=1.0,0.15:deblock=-1,-1`) at ~0% extra CPU overhead.
  - Restored AMD AMF 1080p60 live Auto on Polaris/RX 580 to `SPEED` + `1 ref` + `VBAQ = false` so VCE never contends with 3D gameplay shaders, while keeping `v2.14.1`'s planar audio ring buffer, shared buffer pool, DWM crop cache, and UI caching.

## v2.14.2
- **Stutter-Free Frame-Threaded x264 & Sharper Live Quality (`src/encode/cpu_encoder.cpp`, `src/encode/amf_encoder.cpp`, `src/encode/hardware_advisor.h`, `src/encode/encoder_factory.cpp`, `src/mux/async_writer.cpp`, `src/gpu/color_convert.cpp`):**
  - Removed `tune=zerolatency` from `CpuSoftwareEncoder` (which forced synchronous `sliced-threads=1` stalls and disabled `mbtree`, `rc-lookahead`, and B-frames) and switched to OBS-style frame-threaded `libx264` (`sliced-threads=0`, `rc-lookahead=15`, `bframes=2`, `ref=2`, `mbtree=1`, `aq-mode=2`, `psy-rd=1.0,0.15`) with thread count capped to `4..8` so games never starve and stream detail is much sharper.
  - Updated `CpuSoftwareEncoder::UpdateBitrate` to keep `rc_buffer_size` proportional (`1.5x`) during ABR changes, and updated `AsyncWriter` to anchor FLV `firstPtsUs` cleanly at `min(pts, dts)` so B-frame streams never emit negative FLV DTS.
  - Upgraded AMD AMF 1080p60 live Auto from `SPEED` + `1 ref` to `LOW_LATENCY` + `BALANCED` + `2 refs` + `VBAQ` for noticeably sharper GPU live quality without frame stalls, applied `HardwareAdvisor` `suggestedPreset` in `EncoderFactory`, and tuned `ColorConverter` downscale sharpening to `0.28`.

## v2.14.1
- **Core Pipeline, Memory & GPU Optimizations (`src/encode/cpu_encoder.h/.cpp`, `src/mux/av_sync.h`, `src/mux/async_writer.cpp`, `src/gpu/color_convert.h/.cpp`, `src/app/recorder_engine.cpp`, `src/app/win32_ui.cpp`):**
  - Upgraded `CpuSoftwareEncoder` to true 2-slot async pipelined NV12 staging readback (`CopyResource` frame N into slot A while mapping/encoding completed frame N-1 from slot B, draining the final slot cleanly in `Flush`).
  - Added `PlanarAudioRingBuffer` in `src/mux/av_sync.h` and wired it into `AsyncWriter` to replace per-sample `push_back` + `erase` compactions with zero-shift planar ring copies.
  - Added thread-safe, `weak_ptr`-guarded `SharedBufferPool` recycling for `Live + Rec` and `Instant Replay` shared video/audio packets to cut heap churn.
  - Cached `DwmGetWindowAttribute` crop rectangles in `RecorderEngine` (invalidated on `GetWindowStateEpoch()` change, `AccessLost`, or 500 ms interval).
  - Cached `DownscaleConstants` uploads in `ColorConverter::RunSharpenedDownscale` when source/crop dimensions are unchanged.
  - Cached `IsCpuSoftwareEncoderAvailable()`, CPU thread count, and Hardware Advisor label text in `UiState` so `Settings -> Video` does zero redundant probes per paint frame.
  - Added Suite 22 in `tests/recbai_tests.cpp` verifying `PlanarAudioRingBuffer` wrap-around, 5.1 fold-down, dynamic growth, and `SharedBufferPool` recycling/post-destruction safety.

## v2.14.0
- **Smart Hardware Auto-Encoder & CPU x264 Engine (`src/encode/hardware_advisor.h`, `src/encode/cpu_encoder.h/.cpp`, `src/encode/encoder_factory.h/.cpp`, `.github/workflows/release.yml`):**
  - Added `CpuSoftwareEncoder` backed by FFmpeg `libx264` (with `libopenh264` fallback), using a 2-slot D3D11 NV12 staging ring, `zerolatency` CBR + VBV + dynamic bitrate updates, and thread reservation (`threads - 2`, max 12) so gameplay stays responsive.
  - Added `HardwareAdvisor` (`RecommendBestEncoder`) that inspects CPU thread count and GPU vendor/generation to automatically pick the best backend for Live vs Local Recording (e.g., GPU NVENC/RDNA/QSV, CPU x264 for sharp Live H.264 on Polaris GPUs paired with 12+ thread CPUs while keeping Local Recording on GPU HEVC, and universal CPU fallback when no hardware encoder exists).
  - Added **Hardware (`Auto | GPU | CPU x264`)** selector and live **Auto-Detect** summary card in `Settings -> Video`, persisted `EncoderBackend` in `recbai.ini`, switched CI FFmpeg to `gpl-shared` for native `libx264`, and added Suite 21 unit tests.

## v2.13.0
- **OBS-Style Connection Speed Test & Bitrate Advisor (`src/mux/stream_utils.h`, `src/ui/ui_utils.h`, `src/app/win32_ui.cpp`):**
  - Added `MeasureUploadBandwidthKbps()` using incompressible keep-alive HTTPS POST probes (with warm-up discard and server-ack timing so OS TCP send buffers cannot inflate upload speed).
  - Added `RecommendStreamSettings()` reserving 25% upload headroom + 128 Kbps audio to suggest the optimal RecBai/Facebook Live CBR preset (`2,500` to `9,000 Kbps`), resolution (`720p` / `1080p`), and framerate (`30` / `60 FPS`).
  - Upgraded the `Settings -> Stream` info card to show measured upload speed, RTMPS latency, quality rating, suggested settings, and a one-click **Apply Suggested** button (`StreamApplyRecBtn`), and converted the test worker to a joinable `streamTestThread`.
  - Added Suite 20 in `tests/recbai_tests.cpp` verifying all 6 bitrate/resolution recommendation tiers.

## v2.12.4
- **RTMPS Network, GPU & Logger Optimizations (`src/mux/async_writer.cpp`, `src/util/logger.h`, `src/gpu/color_convert.cpp`, `src/app/recorder_engine.cpp`):**
  - Enabled `tcp_nodelay=1` on live RTMPS sockets in `AsyncWriter` to eliminate TCP Nagle buffering jitter, and aborted queued live writes immediately once `ioError_` is set (preventing dead-socket error log floods).
  - Replaced per-line `std::ofstream` open/close in `LogLine` with a single persistent stream so logging never triggers repeated file-open or antivirus scan latency spikes.
  - Used `D3D11_VIDEO_USAGE_PLAYBACK_NORMAL` in `ColorConverter` for 1:1 non-scaled BGRA->NV12 conversion (keeping `OPTIMAL_QUALITY` when scaling).
  - Fixed missing `priorStreamBytes`/`priorStreamWritten` accumulation in the main-loop reconnect path and synced `sCfg.video.bitrateKbps = abrCtrl.CurrentKbps()` before auto-reconnecting.

## v2.12.3
- **Alt+Tab / Fullscreen Switch Survival Fix (`src/capture/dxgi_capture.h/.cpp`, `src/capture/game_watcher.cpp`, `src/app/recorder_engine.cpp`):**
  - Fixed `DxgiCapture::AcquireFrame()` and `GameCaptureSource::AcquireFrame()` returning fatal `CaptureResult::Error` when `duplication_` / `active_` was null after a transient `E_ACCESSDENIED (0x80070005)` failure during Alt+Tab or display-mode changes; both now return `CaptureResult::AccessLost` so the session never terminates.
  - Updated `RecorderEngine`'s `AccessLost` handler to preserve `lastLiveNv12Ptr`, retry `capture->Recreate()` cleanly every 100 ms, and continue emitting 60.00 FPS CFR heartbeat frames (from `lastLiveNv12Ptr` or `brbNv12Tex`) during Alt+Tab or UAC prompts so Facebook Live never stalls or disconnects.
  - Rate-limited transient `DuplicateOutput` warnings in `DxgiCapture` to once every 2 seconds.
- **Auto-Reconnect Telemetry Audit Fixes (`src/app/recorder_engine.cpp`, `tests/recbai_tests.cpp`):**
  - Reset `lastStreamDrops = 0` upon successful RTMPS reconnect so `AdaptiveBitrateController` tracks post-reconnect drops accurately, and accumulated `priorStreamBytes` / `priorStreamWritten` across reconnects so `Session End` stats never reset to `0`.
  - Added Suite 19 in `tests/recbai_tests.cpp` verifying 60.00 FPS CFR continuity across a simulated 600 ms Alt+Tab blackout.

## v2.12.2
- **True 60.0 FPS Zero-Contention Pipeline (`src/app/recorder_engine.cpp`, `src/encode/amf_encoder.cpp`):**
  - Replaced the contending 2-thread D3D11 `liveCapThread` (which caused 19-34 ms `ID3D11Multithread` lock stalls on AMD Polaris and locked 100 Hz capture to 50 fps) with a single-threaded zero-copy `AcquireFrame -> Convert -> ReleaseFrame -> EncodeFrame` pipeline that releases DXGI desktop frames immediately before encoding while keeping 0% background UI GPU usage and `+5` GPU thread priority.
  - Stopped mutating `AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE` during dynamic bitrate updates in `AmfEncoder::UpdateBitrate()` so Polaris VCE 3.4 no longer stalls its rate-control pipeline mid-stream.
- **Adaptive Ceiling ABR & Zero-Stutter Queueing (`src/mux/av_sync.h`, `src/mux/async_writer.cpp`, `src/app/recorder_engine.cpp`, `tests/recbai_tests.cpp`):**
  - Added `AdaptiveBitrateController` with a learned `safeCeilingKbps` (holding 45s after congestion before gently probing `+250 Kbps`) and raised `AsyncWriter`'s live flush threshold from `60` to `120` frames, eliminating the 10-second sawtooth loop that dropped 119 frames (a full 2s GOP) whenever target bitrate exceeded actual upload throughput.
  - Added Suite 18 in `tests/recbai_tests.cpp` verifying learned ABR ceiling convergence and 45s probe behavior.

## v2.12.1
- **Gameplay GPU Contention & Audit Fixes (`src/app/win32_ui.cpp`, `src/app/recorder_engine.cpp`, `src/capture/dxgi_capture.h/.cpp`, `src/ui/status_overlay.h/.cpp`):**
  - Fixed RecBai's main window running a continuous 60-100 FPS VSync Direct2D/Winter Snow render loop and 100 ms repaints in the background behind fullscreen/borderless games during recording/streaming (`TickUiAnimation`, `WM_ACTIVATE`, `kStatsTimerId`), reducing background UI GPU load to 0% during gameplay.
  - Paced `liveCapThread`'s GPU `ColorConverter::Convert` + `CopyResource` to ~75% of the target frame interval and removed redundant `ID3D11DeviceContext::Flush()` calls on the shared context, cutting ~35-50% of capture GPU work and ~80 GPU flushes/sec on 100/144 Hz monitors.
  - Fixed a `ColorConverter` thread-safety race when toggling custom BRB images during live streams by pre-loading `brbNv12Tex` before launching `liveCapThread`.
  - Eliminated duplicate `GetCursorInfo()` syscalls per frame in `DxgiCapture` and throttled `StatusOverlay` pulse repaints to ~5 Hz.

## v2.12.0
- **Decoupled 60.000 Hz High-Resolution Live Engine (`src/util/clock.h`, `src/mux/av_sync.h`, `src/app/recorder_engine.cpp`):**
  - Added `HighResWaitableTimer` (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` with automatic pre-1803 fallback) and `TripleBufferMailbox` (race-free 3-slot NV12 texture handoff).
  - Decoupled live capture onto a dedicated `liveCapThread` producer that immediately converts and releases DXGI/WGC frames while the `THREAD_PRIORITY_HIGHEST` encode loop wakes on exact `16.667 ms` ticks independent of 100/144 Hz monitor refresh timing.
- **GPU Thread Priority Boost (`src/gpu/d3d_context.cpp`, `src/app/recorder_engine.cpp`):**
  - Boosted `D3DContext::SetGpuThreadPriority` to `+5` with automatic `+2`/`+1` fallback on non-elevated processes and diagnostic logging.
- **Real Unique-FPS vs Encoded-FPS & Encode-Time Telemetry (`src/app/recorder_engine.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added 1-second windowed `avgFps` (encoded), `uniqueFps` (captured), and exponentially smoothed `encodeMs` (GPU encode time per frame) to `RecorderStats`, the live UI telemetry strip, 10-second live diagnostic logs, and Session End logs.
  - Added Suite 17 in `tests/recbai_tests.cpp` stress-testing `TripleBufferMailbox` across concurrent producer/consumer threads.

## v2.11.5
- **Critical 100 Hz -> 60 FPS Stutter & GPU Overhead Fixes (`src/mux/av_sync.h`, `src/capture/dxgi_capture.cpp`, `src/encode/amf_encoder.cpp`, `src/mux/async_writer.cpp`, `tests/recbai_tests.cpp`):**
  - Fixed `CfrPacer::OnTimeout()` firing with 0 ms grace and injecting 1 stale duplicate every 3rd frame on 100 Hz monitors (throwing away real frames 2 ms later). Adding a full `frameIntervalUs` grace window yields 300/300 fresh real frames with 0 stale duplicates on 60/100/144 Hz monitors while still holding CFR during genuine pauses or FPS dips.
  - Optimized `DxgiCapture::AcquireFrame()` to skip the 1080p `cursorCanvas_` GPU `CopyResource` whenever the OS cursor is hidden or off-monitor during gameplay.
  - Disabled `AMF_VIDEO_ENCODER_ENABLE_VBAQ` compute overhead during 1080p60 live CBR encoding on RX 580 / Polaris to prevent encoder stalls under heavy GPU load.
  - Hoisted `waitingForKeyAfterFlush` outside `AsyncWriter`'s worker loop so congestion drops always resume cleanly on a keyframe.
  - Upgraded Suite 16 in `tests/recbai_tests.cpp` to simulate 100 Hz + 4 ms timeout capture and assert `dup100 == 0`.

## v2.11.4
- **Critical No-Sound & Interleaving Fixes (`src/mux/av_sync.h`, `src/mux/async_writer.cpp`, `src/audio/wasapi_capture.cpp`, `src/app/recorder_engine.cpp`):**
  - Fixed missing/chopped audio by replacing `-10 ms` jitter trimming with a jitter-safe deadband (`-30 ms`..`+40 ms` steady-state, `5 ms` initial lock) and adding monotonic burst-safe WASAPI timestamp tracking (`WasapiTimestampTracker`).
  - Switched `AsyncWriter`'s worker loop to round-robin interleaved draining (up to 2 video packets + 6 audio chunks per turn), restored `max_interleave_delta = 1,000,000` us, added `MonotonicAudioDts` to prevent FLV millisecond `EINVAL` rejections, and unified pre-handshake audio gating (`captureReady`) across both local and live writers.
- **Critical Video Lag & Zero-Copy Fixes (`src/encode/amf_encoder.cpp`, `src/app/recorder_engine.cpp`):**
  - Fixed `AmfEncoder::EncodeFrame` never resetting `forceKeyframe_ = false` (which previously forced per-frame DX11 surface allocation and IDR keyframes after any reconnect/BRB).
  - Tuned AMD AMF H.264 1080p60 live CBR for Polaris / RX 580 real-time throughput (`USAGE_LOW_LATENCY`, `SPEED` preset on 1080p60 Auto, `1` ref frame, `0` B-frames, `RATE_CONTROL_SKIP_FRAME_ENABLE = false`, and removed unstable CBR QP overrides).
  - Removed the per-frame 1080p NV12 VRAM `CopyResource` in `RecorderEngine`'s CFR duplicator by reusing `ColorConverter`'s persistent NV12 pool zero-copy (`CfrPacer`).
- **Expanded Automated Stress Testing (`tests/recbai_tests.cpp`):**
  - Added Suite 15 (10,000-chunk WASAPI burst/jitter A/V sync + FLV monotonic DTS test) and Suite 16 (100 Hz, 144 Hz, and 30 FPS dip 60.00 FPS CFR pacing stress test).

## v2.11.3
- **Rhythm-Game Live Audio Sync Fix (`src/audio/wasapi_capture.cpp`, `src/mux/async_writer.h/.cpp`, `src/app/recorder_engine.h/.cpp`, `src/app/settings.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Fixed +21.3 ms FLV/RTMPS audio delay by dropping FFmpeg's negative-PTS AAC priming packet in live FLV mode so real audio starts at `0 ms` aligned with video.
  - Fixed WASAPI loopback future-clock bias by clamping `qpcPos100ns` to never exceed capture start (`nowUs - pktDurUs + 2 ms`), preventing Windows DAC playout timestamps from injecting up to +50 ms of silence.
  - Gated live audio pushing behind `streamReady` and rebased `sessionStartUs` immediately after the RTMPS handshake finishes so pre-connect audio never skews initial sync.
  - Tightened audio lag trimming to `-10 ms`, reduced live `max_interleave_delta` to `250 ms`, and added a persisted **Audio Sync Offset (`-250` to `+250 ms`)** control in `Settings -> Audio`.

## v2.11.2
- **True CFR 60 FPS Live Pacing (`src/app/recorder_engine.cpp`):**
  - Fixed `minFrameIntervalUs` to pace against `encCfg.fpsNum` instead of uncapped `config.fps`, preventing 75-165 FPS settings from over-feeding a 60 FPS CBR stream encoder.
  - Added exact rational Constant Frame Rate (CFR) timestamping (`cfrFrameIndex * 1,000,000 / targetFps`) with GPU-cached `lastLiveNv12Tex` frame duplication on `Timeout` frames so Facebook Live receives a rock-solid 60.00 fps cadence on 100 Hz / 144 Hz monitors and during brief FPS dips.
- **Crisper AMD AMF Live CBR Quality & Calm ABR (`src/encode/amf_encoder.cpp`, `src/app/recorder_engine.cpp`):**
  - Switched AMD AMF H.264 <=60 FPS live CBR from `USAGE_LOW_LATENCY` / `BALANCED` to `USAGE_TRANSCONDING` / `QUALITY` preset, expanded VBV buffer to `1.5x` target bitrate, disabled `ENFORCE_HRD` and `RATE_CONTROL_SKIP_FRAME_ENABLE`, and bounded QP (`18..40`) to eliminate periodic motion blur and frame skips on RX 580 / Polaris.
  - Tuned Dynamic Bitrate (ABR) to require sustained congestion (`pending >= 45` for 2 consecutive checks or actual drops), step down gently (`-15%`), and recover faster (`+750 Kbps` every 4s) so normal 2-second keyframe bursts on healthy connections never blur the broadcast.

## v2.11.1
- **Facebook Live 1080p60 Ingest Fix & Optimization (`src/app/recorder_engine.cpp`, `src/encode/amf_encoder.cpp`, `src/mux/async_writer.cpp`, `src/app/settings.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Changed default `StreamResolution` from `936p` (which Facebook Live downscales to 720p) to `1080p (1920x1080 FB Live)` and default `StreamBitrateKbps` to `6,000 Kbps`.
  - Locked live stream output dimensions in `RecorderEngine` to the exact selected stream resolution (`1920x1080` or `1280x720`) so slight Active Game border crops (e.g., `1916x1076`) or smaller game windows never cause Facebook to downgrade the stream to 720p.
  - Set explicit H.264 Profile Level `4.2` for `1080p 60fps` (and `4.1` for `1080p 30fps`) in `AmfEncoder` CBR mode, and populated `videoStream->codecpar->bit_rate` in `AsyncWriter` so FLV `onMetaData` reports the exact `videodatarate` to Facebook Live.
  - Added `9,000 Kbps (1080p60 Max)` to the stream bitrate dropdown and automatically aligned `Stream Size` to `1080p` whenever a `1080p` bitrate preset is selected for Facebook Live.

## v2.11.0
- **Silky Direct2D Rendering & Animation Polish (`src/ui/d2d_renderer.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added subtle 1px frosted top-edge sheens on charcoal studio cards, soft hover glow halos on sliders, elastic horizontal pill-stretch mid-transition with per-channel accents (Blue Mic, Amber Game Audio, Green Preview) on toggle switches, blue expanding ripples on the Live hero button, and gentle parallax wind gusts on the Winter Snow overlay.
  - Added smooth slider thumb interpolation (`animQualSlider`, `animSysVolSlider`, `animMicVolSlider`), subtle tab/sub-tab slide-in reveal (`animTabReveal` via GPU `SetTranslateY`), and full `pressRc()` / `btnFill()` tactile springs across all 23 previously unanimated buttons in Library and Settings.
- **Balanced Button Arrangement & Context-Aware Footer (`src/app/win32_ui.cpp`):**
  - Baseline-aligned the Left Studio Control `OUTPUT MODE` bar flush with the Right Mixer status bar, and expanded multi-button rows in `Settings -> Video` (`Choose Folder | Open Folder`), `Settings -> Stream` (`Paste URL | Reset FB | Test Server`, `Paste Key | Show | Clear`), and `Settings -> General` (`Check Updates | What's New | About`) cleanly edge-to-edge.
  - Updated the footer hotkey strip to adapt dynamically (`Live`/`BRB` in streaming mode and appending `Replay` when Instant Replay is enabled) and refreshed the About card description.
- **Codebase Audit Fixes & Cache Optimization (`src/ui/d2d_renderer.cpp`, `src/ui/d2d_dropdown.cpp`, `src/ui/trim_studio.cpp`, `src/app/win32_ui.cpp`):**
  - Eliminated DirectWrite `layoutCache_` thrashing by disabling caching on dynamic labels (`pctBuf`, `qSubBuf`, `hdr`, `searchDisp`) and raising the static label cache capacity from 256 to 512.
  - Fixed blank popups after `D2DERR_RECREATE_TARGET` and `ERROR_CLASS_ALREADY_EXISTS` handling in both `D2dDropdown` and `TrimStudio`.

## v2.10.2
- **Scrollable What's New & InfoDialog Optimizations (`src/ui/info_dialogs.h/.cpp`):**
  - Added full vertical scrolling for long release notes via `WM_MOUSEWHEEL` (eased smooth scroll with idle-zero timer), keyboard navigation (`Up`/`Down`/`PageUp`/`PageDown`/`Home`/`End`), and a slim Direct2D scrollbar with draggable thumb and click-to-jump track.
  - Cached `IDWriteTextLayout` across repaints with styled bold version headers (`v2.x.x`), amber `(Latest)` highlight, semi-bold bullet headings, and subtle top/bottom edge fade gradients.
  - Consolidated duplicate `RegisterClassExW` logic into `EnsureWindowClassRegistered()`, fixed blank dialogs on `D2DERR_RECREATE_TARGET` with immediate `InvalidateRect`, and refreshed the `About RecBai` feature summary.

## v2.10.1
- **In-Game Status Overlay Reliability & Audit Fixes (`src/ui/status_overlay.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added `StatusOverlay::EnsureTopmost()` Z-order auditing (walking `GW_HWNDPREV` and `WS_EX_TOPMOST`) and `SetWindowPos(..., HWND_TOPMOST, ..., SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOOWNERZORDER)` so borderless fullscreen games and third-party overlays can no longer bury the status pill behind the game.
  - Added `RefreshActiveOverlayMonitor()` (polled every 500 ms while recording and on `WM_DISPLAYCHANGE`) so resolution switches (including 4:3 stretched), late game launches, and multi-monitor setups always keep the overlay pinned inside the visible corner.
  - Fixed invisible/blank overlay frames after fullscreen GPU mode switches by invalidating immediately on `D2DERR_RECREATE_TARGET` and `WM_DISPLAYCHANGE`, added `WM_MOUSEACTIVATE` -> `MA_NOACTIVATE`, and added an empty-rect safety fallback.

## v2.10.0
- **Instant Replay UI & Zero-Copy Engine (`src/mux/replay_buffer.h`, `src/mux/async_writer.h`, `src/app/recorder_engine.h/.cpp`, `src/app/settings.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Wired `ReplayBuffer` into `RecorderEngine` using a single shared `std::shared_ptr` allocation across Replay, Live Stream, and Local Record (zero extra deep copies) and backpressure-safe background `SaveReplay()` muxing on a joinable `replaySaveThread` so 30s-90s snapshots never overflow SPSC queues.
  - Added **Instant Replay Buffer** toggle + duration cycle (`15s` / `30s` / `60s` / `90s`) in `Settings -> General`, configurable **Save Instant Replay** global hotkey (`F9` default, including fallback LL keyboard hook), and an in-session **Replay** pill button next to the hero STOP/END button.
- **Interactive Inline Volume Sliders on Main Mixer (`src/app/win32_ui.cpp`):**
  - Added live interactive `0-150%` horizontal volume sliders with percentage readouts directly inside the Microphone and Game Audio rows of the right-hand Quick Audio & Stream Mixer card (`QuickMicVolSlider`, `QuickSysVolSlider`), updating `RecorderEngine` lock-free atomics in real time.
- **Custom BRB Privacy Image Overlay (`CMakeLists.txt`, `src/ui/ui_utils.h`, `src/app/recorder_engine.cpp`, `src/app/win32_ui.cpp`):**
  - Added `PickImageFileDialog` (`*.png;*.jpg;*.jpeg;*.bmp`), `BrbImagePath` persistence, WIC image decoding (`windowscodecs`), and centered aspect-fill GPU BGRA-to-NV12 conversion for custom Live BRB banners with **Browse / Clear** buttons in `Settings -> Stream` (falling back automatically to the built-in standby screen).
  - Added Suite 14 unit tests in `tests/recbai_tests.cpp` verifying zero-copy `ReplayBuffer` audio/video snapshot extraction and GOP-aligned eviction.

## v2.9.1
- **Full-Area Bug Fixes & Stability (`src/app/win32_ui.cpp`, `src/gpu/color_convert.cpp`, `src/mux/async_writer.cpp`):**
  - Fixed Active Game capture exclusion timing in `ToggleRecording` by calling `UpdateMainWindowCaptureExclusion(st)` after `st.engine.Start(cfg)` succeeds (when `IsRecording()` is true), preventing the RecBai window from appearing in DXGI game captures.
  - Fixed transient DXGI/WGC texture pinning in `ColorConverter::RunSharpenedDownscale` by honoring `cacheInputView`, preventing stale WGC pool frames or `DXGI_ERROR_ACCESS_LOST` when downscaling (1080p -> 936p/720p).
  - Guarded `AsyncWriter` audio flushes on dead RTMPS sockets (`ioError_`) to prevent 6-second shutdown hangs, skipped `DeleteFileW` on stream URLs when stopped before first keyframe, and added an automatic 48 kHz stereo silent AAC track when going live with both Game Audio and Mic muted (required by Facebook Live).
- **UI Responsiveness & Render Optimizations (`src/ui/d2d_renderer.cpp`, `src/app/win32_ui.cpp`, `src/ui/info_dialogs.cpp`):**
  - Fixed double-VSync wait in `D2dRenderer::WaitForVSync` on non-waitable fallback swapchains and precomputed all 48 Winter Snow flake seeds into a static table for lower per-frame CPU overhead.
  - Fixed missing `StartUiAnimation(st)` on `QuickGameAudioPill`, added immediate `ComputeLayout(st)` on tab/preview/output-mode/recording transitions, bolded the active Output Mode label, fixed Live start status copy, and made `About` / `What's New` headings dynamic.

## v2.9.0
- **Two-Column Studio Dashboard UI (`src/app/win32_ui.cpp`, `src/ui/d2d_renderer.h/.cpp`):**
  - Replaced the 3-pill navigation row with a clean left-aligned underline tab bar (`Record`, `Library`, `Settings`).
  - Organized the Record screen into two balanced cards: **Studio Control** on the left (Capture Source, detected target + refresh, animated `REC` / `LIVE` / `LIVE+REC` hero button, and Output Mode switcher) and **Quick Audio & Stream Mixer** on the right (Microphone, Game Audio, Live Preview, and Stream Destination / Recording Quality rows with animated toggle switches, live peak meters, inline `Test` server button, and bottom status bar).
  - When Live Preview is toggled ON, the Right card displays the 16:9 confidence preview above a compact 2x2 quick-toggle grid while keeping Studio Control anchored on the left.

## v2.8.2
- **Fixed Missing Audio in Local Recorded Clips (`src/app/recorder_engine.cpp`):**
  - Restored the missing `else` branch in both the WASAPI system loopback and microphone callbacks so `RecordLocal` mode pushes mixed audio to `writer.PushAudio(...)` as intended.
  - Fixed Live-only buffer pool recycling and wired BRB audio muting + stream mic ducking into `mixer.MixIntoSystem`.
- **Fixed Active Game Capturing Whole Screen (`src/capture/game_watcher.h/.cpp`, `src/app/recorder_engine.cpp`, `src/app/win32_ui.cpp`):**
  - Updated `GameCaptureSource` to prioritize the detected game window (`FindBestGameWindow`), expose `TrackedWindow()` and `ActiveMonitorRect()`, use borderless WGC isolation on Windows 11, and pair zero-border DXGI capture on Windows 10 with live GPU window cropping in `RecorderEngine` so windowed games never capture the whole screen or taskbar.
  - Automatically excluded the RecBai window from capture (`WDA_EXCLUDEFROMCAPTURE`) only while recording in Active Game mode, restoring screenshotability (`WDA_NONE`) immediately on Stop.

## v2.8.1
- **NVENC, AMF & Media Foundation Encoder Fixes (`src/encode/nvenc_encoder.h/.cpp`, `src/encode/amf_encoder.cpp`, `src/encode/mf_hw_encoder.cpp`):**
  - Fixed MSVC compile error in `NvencEncoder` by moving `enableFillerDataInsertion` from `NV_ENC_RC_PARAMS` to `NV_ENC_CONFIG_H264`/`NV_ENC_CONFIG_HEVC`, and persisted exact session `initParams`/`encCfg` so `nvEncReconfigureEncoder` preserves async mode, VUI, and SPS/PPS settings.
  - Prevented `AmfEncoder::ForceNextKeyframe()` from stamping persistent IDR/SPS/PPS flags onto reusable `surfacePool_` surfaces.
  - Applied `MfHwEncoder::ForceNextKeyframe()` to both synchronous and asynchronous Media Foundation MFTs.
- **Zero-Copy, Auto-Reconnect & BRB Hardening (`src/mux/async_writer.cpp`, `src/mux/replay_buffer.h`, `src/app/recorder_engine.cpp`):**
  - Fixed `ContainsIdrNal(pkt.Payload())` in `AsyncWriter` and `Payload()` accounting in `ReplayBuffer` for zero-copy `Live + Rec` packets.
  - Drained stale pre-disconnect video/audio SPSC queues inside `AsyncWriter::Start()` before restarting RTMPS on reconnect.
  - Added missing `<cwchar>` include in `recorder_engine.cpp`, fixed `Live + Rec` infinite reconnect loop after max attempts, and added disconnect detection + bitrate telemetry updates during BRB Privacy Screen frames.
- **UI Lifetime & Overlay Polish (`src/app/win32_ui.cpp`, `src/ui/status_overlay.cpp`):**
  - Replaced raw `UiState*` in the `Test Server` background thread with a `std::shared_ptr<StreamTestShared>` guard to eliminate shutdown use-after-free races.
  - Widened `StatusOverlay` (`118`/`158` DIP) so `RECONN 00:12`, `BRB 00:12`, and `LIVE 1:02:03` never clip, and displayed live ABR bitrate reductions in telemetry.

## v2.8.0
- **Connection Stability & Zero-Drop Live Streaming (`src/app/recorder_engine.h/.cpp`, `src/mux/async_writer.h/.cpp`, `src/encode/*`, `src/mux/spsc_queue.h`):**
  - Added **Auto-Reconnect with Exponential Backoff** (3s -> 6s -> 12s, up to 6 attempts) that keeps capture and local `Live + Rec` recording running uninterrupted and forces an immediate IDR keyframe upon reconnect.
  - Added **OBS-Style Dynamic Bitrate Adaptation (Auto-ABR)** via runtime `IVideoEncoder::UpdateBitrate()` across AMD AMF, NVIDIA NVENC (`nvEncReconfigureEncoder`), and Media Foundation, automatically stepping CBR down during upload congestion and ramping back up once clear.
  - Added **Smart Congestion Queue Flushing** in `AsyncWriter` (`streamMode`) to drop stale P-frames when queue depth exceeds ~1 second and resync cleanly on the next IDR keyframe.
  - Added a **Test Server** button in `Settings -> Stream` (`ParseStreamEndpoint` + `TestRtmpEndpointWinHttp`) for pre-stream TCP/TLS reachability and latency verification.
- **Visual, Audio & Privacy Stream Quality (`src/app/recorder_engine.cpp`, `src/audio/audio_mixer.h`, `src/app/settings.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added a dedicated **Stream Resolution** selector (`Match Recording`, `1080p`, `936p (1664x936 Sweet Spot)`, `720p`) paired with the 16-tap Catmull-Rom downscaler.
  - Added a **BRB / Privacy Screen** button & hotkey (`F12` while live) that encodes a zero-CPU GPU standby NV12 frame and mutes mic/game audio while keeping the Facebook Live connection alive.
  - Added optional **Stream Mic Ducking (-5 dB)** in `AudioMixer::MixIntoSystem` and a **color-coded Stream Health dot** (Green = Good, Amber = Congested/BRB, Red = Reconnecting) in the in-game `StatusOverlay` and main status pill.
- **Zero-Copy `Live + Rec` Performance (`src/encode/video_encoder.h`, `src/audio/wasapi_capture.h`, `src/mux/async_writer.cpp`, `src/app/recorder_engine.cpp`):**
  - Replaced per-frame `EncodedPacket` and `AudioChunk` deep copies in `StreamAndRecord` mode with `std::shared_ptr` payload sharing between the local writer and stream writer.
  - Added Suite 13 in `tests/recbai_tests.cpp` verifying endpoint parsing, zero-copy payload sharing, `SpscQueue::Size()` wraparound, and mic ducking.

## v2.7.1
- **Critical NVENC & AMD AMF Streaming Fixes (`src/encode/nvenc_encoder.cpp`, `src/encode/amf_encoder.cpp`):**
  - Fixed a misplaced `RateControlMode::CBR` branch in `NvencEncoder` that previously sat inside the `CQP` codec switch, enabled `enableFillerDataInsertion = 1` for strict CBR, and disabled B-frames when `lowLatency` is true.
  - Updated `AmfEncoder` H.264 streaming mode (`lowLatency`) to use `AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY`, `0` B-frames, `AMF_VIDEO_ENCODER_ENFORCE_HRD = true`, and a CBR-preserving Stage 2 fallback.
- **FLV / RTMPS Audio & Disconnect Hardening (`src/mux/async_writer.cpp`):**
  - Added automatic 5.1/7.1-to-stereo downmixing in `AudioTrackState` when streaming over FLV/RTMPS so surround headsets never fail header initialization.
  - Enabled `AVFMT_FLAG_FLUSH_PACKETS` and 1-second `max_interleave_delta` for low-latency live output, propagated audio write errors to `ioError_`, and skipped `av_write_trailer` on dead sockets so stopping after a disconnect never hangs.
- **Engine & UI Polish (`src/app/recorder_engine.cpp`, `src/app/win32_ui.cpp`):**
  - Fixed Live-only audio buffer pool recycling, bitrate/packet telemetry, and local file-size auto-stop scoping in `RecorderEngine`.
  - Guarded Pause during live streaming (preventing Facebook disconnects), fixed `FinalizeStoppedSession` so pure live streams never trigger Post-Record Trim Studio on older files, updated the in-game `StatusOverlay` to display `LIVE 00:00` with a blue dot, and ensured EcoQoS resets on all window restore paths.

## v2.7.0
- **Facebook Live & Custom RTMPS Streaming Engine (`src/mux/async_writer.h/.cpp`, `src/mux/stream_utils.h`, `src/app/recorder_engine.h/.cpp`, `src/encode/*`, `vcpkg.json`):**
  - Added `RateControlMode::CBR` with VBV buffer control, filler data, and repeating SPS/PPS headers across AMD AMF, NVIDIA NVENC, and Media Foundation encoders.
  - Extended `AsyncWriter` with an FLV-over-RTMPS output path (`avformat_network_init`, `rw_timeout`, `flvflags=no_duration_filesize`, and `HasIoError()` disconnect detection) and added `openssl` to `vcpkg.json`.
  - Added `OutputMode` (`RecordLocal`, `LiveStream`, `StreamAndRecord`) in `RecorderEngine`, automatically enforcing Facebook Live compliance (H.264 CBR, 2s GOP, max 60 FPS, 128 Kbps AAC stereo) and supporting simultaneous Live + Local Recording from a single hardware encode.
- **Minimalist Live UI & Settings -> Stream (`src/app/win32_ui.cpp`, `src/ui/d2d_renderer.h/.cpp`, `src/app/settings.h/.cpp`, `src/ui/ui_utils.h`):**
  - Added a left-aligned `Record | Go Live | Live+Rec` segmented switcher in the navigation bar, Facebook Live blue animated hero button (`LIVE` -> `END`), and `LIVE • 00:00:00` status pill.
  - Added a `Stream` sub-tab in Settings with Service selector (`Facebook Live` / `Custom RTMP`), Server URL Paste/Reset, privacy-masked Stream Key with Show/Hide/Paste/Clear, Bitrate selector (2,500-8,000 Kbps CBR), and an `Open Facebook Live Producer` shortcut.
  - Added Suite 12 unit tests in `tests/recbai_tests.cpp` covering stream URL validation, normalization, and key masking.

## v2.6.0
- **Engine & Crash-Safe Recording (`src/app/recorder_engine.cpp`, `src/gpu/d3d_context.h/.cpp`, `src/mux/async_writer.cpp`, `src/mux/replay_buffer.h`):**
  - Registered the capture/encode worker with Windows MMCSS (`AvSetMmThreadCharacteristicsW` via `avrt.dll`) and enabled `IDXGIDevice::SetGPUThreadPriority(1)` on the recording D3D11 device to prevent micro-stutters under 95%+ GPU game load.
  - Switched MP4 muxing to crash-safe fragmented MP4 (`+frag_keyframe+empty_moov+default_base_moof`) with a 1 MB sequential `AVIOContext` write buffer (`blocksize=1048576`), making Stop instantaneous and keeping recordings playable after hard crashes.
  - Added `ReplayBuffer` (`src/mux/replay_buffer.h`), a bounded circular RAM ring for keyframe-aligned compressed video & audio snapshots, verified by Suite 11 in `tests/recbai_tests.cpp`.
- **Recording Quality & File Size (`src/gpu/color_convert.h/.cpp`, `src/encode/video_encoder.h`, `src/encode/amf_encoder.cpp`, `src/encode/nvenc_encoder.cpp`, `src/app/settings.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Upgraded GPU downscaling from 5-tap bilinear to a 16-tap (4x4) Catmull-Rom Bicubic shader with anti-ringing neighborhood clamping for sharper downscaled text and foliage.
  - Added an **Encoder Preset** selector (`Auto`, `Quality`, `Balanced`, `Speed`) in `Settings -> Video & Output` (persisted as `EncoderPreset` in `recbai.ini`) mapped to both AMD AMF and NVIDIA NVENC, plus explicit BT.709 color profile signaling on AMF.
- **Lower Resource Consumption (`src/gpu/color_convert.cpp`, `src/ui/ui_utils.h`, `src/app/win32_ui.cpp`):**
  - Enabled bounded D3D11 SRV and `VideoProcessorInputView` caching across rotating WGC texture pools (`kMaxCachedInputViews = 12`) to eliminate per-frame driver allocations.
  - Added Windows EcoQoS (`PROCESS_POWER_THROTTLING_EXECUTION_SPEED`) and working-set trimming (`SetProcessWorkingSetSize`) when hidden to tray while idle, automatically restoring normal QoS on window restore or recording start.

## v2.5.7
- **Removed Yellow Capture Border in Active Game Mode (`src/capture/game_watcher.cpp`, `src/capture/wgc_capture.cpp`):**
  - Prioritized zero-copy DXGI Desktop Duplication in `GameCaptureSource` so Active Game recordings never display the Windows yellow WGC border (falling back to WGC only if DXGI fails).
  - Hardened `WgcCapture::InitializeFromItem` to request `GraphicsCaptureAccessKind::Borderless` once via an MTA helper when called from STA threads (so Window mode and Live Preview also stay borderless on Windows 11).
- **True DXGI VSync UI Render Loop (`src/ui/d2d_renderer.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Enabled `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT` (`IDXGISwapChain2`) with `SetMaximumFrameLatency(1)` and `WaitForVSync()` (`DwmFlush()` fallback).
  - Replaced legacy 16 ms `WM_TIMER` animations with a VSync-paced QPC delta-time (`dtSec`) render loop so all hover/click springs, snow particles, and REC button ripples run tear-free at your monitor's exact refresh rate (60/75/120/144/165 Hz) while dropping to 0% CPU/GPU when unfocused or idle.
- **Recording & AMD AMF Encoder Optimizations (`src/app/recorder_engine.cpp`, `src/encode/amf_encoder.h/.cpp`):**
  - Eliminated redundant per-frame `SetPaused()` atomic writes in `RecorderEngine::WorkerMain` and reset `nextFrameDueUs` on unpause for immediate first-frame capture after resuming.
  - Cached native `ID3D11Texture2D*` plane pointers alongside `AmfEncoder::surfacePool_` to remove per-frame virtual `GetPlaneAt(0)->GetNative()` lookups.

## v2.5.6
- **Fixed Active Game Live Preview Hall-of-Mirrors (`src/app/win32_ui.cpp`):**
  - Updated `StartLivePreview` to use isolated `WgcCapture::InitializeForWindow` for all non-minimized games in Active Game mode (including borderless fullscreen games like SilverPalace), eliminating the RecBai window and Windows taskbar from the game preview while keeping RecBai screenshotable (`WDA_NONE`).
  - Added scoped DXGI-fallback capture exclusion (`previewUsingDxgiFallback`) only when WGC is blocked by anti-cheat, restoring `WDA_NONE` immediately when preview stops.
- **Winter Snow Theme (`src/ui/d2d_renderer.h/.cpp`, `src/app/settings.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added a GPU-rendered 3-layer falling snow overlay (`DrawWinterSnowOverlay`, 48 deterministic snowflakes with sinusoidal wind drift and soft frosted header glow, zero per-frame allocations) that automatically pauses when unfocused for 0% background GPU usage while gaming.
  - Added a **Winter Snow Theme** toggle in `Settings -> General` persisted in `recbai.ini` (`WinterTheme=1`).

## v2.5.5
- **Crisp Water-Drop Bubble Sound Engine (`src/ui/ui_utils.h`, `src/app/win32_ui.cpp`):**
  - Replaced `BuildSineChimeWav` with a pre-cached, zero-allocation **Crisp Water-Drop Bubble** synthesizer (`UiSoundCue` + `BuildBubbleCueWav` + `GetCachedBubbleCueWav`) featuring raised-cosine attacks, curved liquid pitch glides (`440 -> 960 Hz` Start, `820 -> 400 Hz` Stop, plus tailored Pause/Resume/Mic/Trim cues), and click-free tails.
  - Removed the artificial `Sleep(30)` delay before recording starts and updated Settings copy (`Audio Cue Sound`).
- **Deep Performance, Window & Test Hardening (`src/app/win32_ui.cpp`, `src/ui/d2d_dropdown.cpp`, `src/ui/status_overlay.cpp`, `src/app/recorder_engine.cpp`, `tests/recbai_tests.cpp`):**
  - Added `windowActive` tracking in `WM_ACTIVATE` so idle 60 FPS REC button breathing pauses automatically when unfocused behind a game (0% idle background GPU overhead) and resumes immediately on focus.
  - Unified 4-corner DWM + Windows 10 full-diameter rounding across `D2dDropdown` (including right-click context menus, widened to 204 DIP min width) and `StatusOverlay`, reset audio peak atomics cleanly on `RecorderEngine::Start()`, and added Suite 10 unit tests.

## v2.5.4
- **Recent Captures Left-Click Play & Right-Click Context Menu (`src/app/win32_ui.cpp`, `src/ui/ui_utils.h`, `src/ui/d2d_dropdown.cpp`):**
  - Left-clicking any `Recent Captures` card now immediately plays the video (even while recording), with a smooth translucent circular Play badge and subtle `1.055x` thumbnail zoom on hover.
  - Right-clicking any `Recent Captures` card (or any row in `Library`) opens a dark Direct2D context menu with **Play Video**, **Trim & Rename...**, **Copy Video File** (`CF_HDROP` for direct `Ctrl+V` into Discord/Explorer), **Copy File Path**, **Show in Explorer** (`explorer.exe /select`), and **Delete Clip** (with red destructive hover styling).
- **60 FPS Smooth Hover & Tactile Click Animations (`src/app/win32_ui.cpp`, `src/ui/d2d_renderer.h/.cpp`):**
  - Added per-control `animHover`, `animPress`, and `animClipRowHover` animation maps that smoothly interpolate colors, borders, and tactile click depression across every header control, tab, mode pill, quick-toggle pill, Recent Capture card, Library row, and Settings button, auto-pruning converged entries so idle CPU/GPU usage stays minimal.

## v2.5.3
- **Left-Preview / Right-Controls Minimal Studio (`src/app/win32_ui.cpp`, `src/ui/d2d_renderer.h/.cpp`):**
  - Implemented the balanced two-column Hero Card when Live Preview is enabled: exact 16:9 Live Preview frame on the left with `LIVE 15 FPS` badge, and a clean right-hand control column stacking the `Active Game | Entire Screen | Custom Window` mode switcher, target selector + refresh row, and the large animated crimson REC button (`Click to Record / or press F11`).
  - Updated `DrawHeroRecordButton` to a vertical stacked white dot + `REC` (morphing to rounded square + `STOP`) layout, added `StrokeDashedRoundRect` for empty `Recent Captures` slots, and reset sliding pill anchors cleanly on window resize.

## v2.5.2
- **Unified Minimalist Live Preview (`src/app/win32_ui.cpp`, `src/ui/d2d_renderer.h/.cpp`):**
  - Replaced the asymmetric split-view preview with a centered vertical layout inside the Hero Card: single-row Source + Target bar on top, exact 16:9 Live Preview frame centered with zero black pillarboxes, and a centered animated crimson REC action capsule directly underneath.
  - Upgraded `Recent Captures` thumbnails to edge-to-edge center-crop fill (`aspectFill = true`) and mathematically centered the `REC`/`STOP` glyph inside the circular red button.
- **Full 4-Corner Rounded Window Fix (`src/ui/ui_utils.h`, `src/app/win32_ui.cpp`):**
  - Extended the DWM frame by 1px (`DwmExtendFrameIntoClientArea`) and cleared legacy GDI regions on Windows 11 so all 4 corners round smoothly around the DXGI flip-model swapchain.
  - Fixed Windows 10 `CreateRoundRectRgn` to pass the full ellipse diameter (`2 * radius`) and added `IsZoomed` work-area clamping in `WM_NCCALCSIZE`.

## v2.5.1
- **Screenshotable Main Window (`src/app/win32_ui.cpp`):** Kept the main RecBai window and owned dialogs on `WDA_NONE` across all capture modes so Windows screenshots (`Win+Shift+S`, `PrintScreen`) always capture the app cleanly, while keeping the click-through in-game `StatusOverlay` excluded from recordings.
- **Fixed Live Preview + Red REC Button Glitch (`src/app/win32_ui.cpp`):** Isolated DXGI Live Preview onto its own dedicated `D3DContext` so `DxgiCapture`'s D3D11 cursor-compositing shaders never mutate `D2dRenderer`'s shared `ID3D11DeviceContext` state, clipped the hero glow to the Hero card, and switched active Live Preview to a clean non-overlapping split-view layout (preview stage on the left, animated crimson REC button on the right).

## v2.5.0
- **Minimalist Single-Action Studio UI (`src/app/win32_ui.cpp`, `src/ui/d2d_renderer.h/.cpp`):**
  - Rebuilt the Record workspace around a spacious dark canvas (`#0E0F12` / `#16181C`) with centered `Record | Library | Settings` navigation, a right-aligned live status pill, an `Active Game | Entire Screen | Custom Window` mode switcher, 4 flat quick-toggle pills (`Mic`, `Game Audio`, `Preview`, `Quality`), and a 3-card `Recent Captures` shelf with instant Trim Studio access.
  - Added a GPU-rendered centerpiece animated crimson REC button (`DrawHeroRecordButton`) featuring a 60 FPS radial-gradient breathing aura, translucent double-ring halo, hover/press spring scaling, smooth white-dot-to-stop-square morphing, and dual staggered expanding radar ripples while actively recording.
  - Reorganized Settings into 3 clean sub-tabs (`Video & Output`, `Audio Mixer`, `General`) so every encoder, audio DSP, multi-track, hotkey, and overlay preference has ample breathing room at 840x584+.
- **Bug Fixes & Polish (`src/app/recorder_engine.cpp`, `src/ui/trim_studio.cpp`, `src/app/win32_ui.cpp`):**
  - Added `WM_DPICHANGED` handling to `TrimStudio` so dragging across mixed-DPI monitors rescales the window, Direct2D target, and decoded preview resolution cleanly.
  - Reset `liveBitrateMbps_` in `RecorderEngine::Stop()` to prevent stale Mbps telemetry on subsequent sessions.
  - Preserved the user's prior Game Audio quality preset (`lastAudioPreset`) when toggling the quick Game Audio pill, and populated `Recent Captures` immediately at startup and on every save/delete/restore.

## v2.4.2
- **Build, Icon & Release Hardening (`src/app/RecBai.manifest`, `src/app/RecBai.rc`, `src/app/RecBai.ico`, `tests/recbai_tests.cpp`):**
  - Bundled `RecBai.manifest` (PerMonitorV2 + Common Controls v6), `RecBai.rc`, and a multi-size uncompressed 32-bit BGRA DIB `RecBai.ico` (16/32/48/64 px) so MSVC `rc.exe` builds cleanly with zero `RC2176` errors.
  - Replaced `assert()` in `tests/recbai_tests.cpp` with an always-active `RECBAI_CHECK()` macro so Release `ctest` enforces every check with zero MSVC `C4189` warnings, and added Suite 9.
- **UI, Tray & Trim Studio Fixes (`src/app/win32_ui.cpp`, `src/ui/trim_studio.cpp`, `src/ui/d2d_renderer.h/.cpp`, `src/ui/info_dialogs.cpp`):**
  - Added a native system tray right-click menu (`Show RecBai`, `Start/Stop Recording`, `Pause/Resume`, `Open Videos Folder`, `Exit`).
  - Fixed Clips thumbnail restoration on `SIZE_RESTORED` and `FinalizeStoppedSession`, and synced `animClipsScroll` reset when filtering Clips.
  - Scaled Trim Studio preview decode resolution by monitor DPI (up to 1080x560 px), synced `I`/`O` trim hotkeys live into active playback loop bounds, and unified the Game Audio slider, Trim Studio waveform/pill, and InfoDialog accents to the v2.4 charcoal + warm amber theme.
  - Improved vertical distribution of the 8 Settings preference rows and removed dead renderer palette constants, unused `TextStyle::ButtonBold` (`fmtButtonBold_`), and unused `VectorIcon::Gear`.
- **Trim & Audio Performance (`src/mux/quick_trim.cpp`):**
  - Deduplicated 4 repeated `GpuPreviewScaler` fallback blocks into `ConvertPreviewFrame`, cached per-stream `baseInTb` in `LosslessTrimVideo`, and added a zero-interpolation 1:1 sample-rate fast path to `ClipAudioPlayer`.

## v2.4.1
- **Gameplay & UI Performance Optimizations (`src/ui/status_overlay.h/.cpp`, `src/ui/d2d_renderer.cpp`, `src/ui/info_dialogs.cpp`, `src/app/win32_ui.cpp`):**
  - Cached `StatusOverlay` position, size, and visual state so `SetWindowPos` and `ID2D1HwndRenderTarget::Resize` only run when geometry changes (eliminates 10 Hz backbuffer reallocation during games).
  - Set `IDXGIDevice1::SetMaximumFrameLatency(1)` on the Direct2D UI swapchain and raised the DirectWrite layout cache cap to 256.
  - Preserved `UiLayout` vector capacities across paint frames (`ResetPreservingCapacity`), fixed minimum-width (840 DIP) header layout with active update progress bar, removed unused `headerH` warning and duplicate `HitTest` branches, and completed Tab focus order across global top-bar controls and FPS pills.
  - Unified `DrawFocusRing`, `DrawCheckbox`, `DrawDropdownField`, and `InfoDialog` (`About` / `What's New`) to the v2.4 charcoal + warm amber theme.
- **Audio, Encoder, Muxer & Trim Studio Hardening (`src/audio/audio_mixer.h`, `src/app/recorder_engine.cpp`, `src/mux/async_writer.cpp`, `src/encode/amf_encoder.cpp`, `src/mux/quick_trim.cpp`, `src/app/updater.cpp`):**
  - Added `FlushDenormal` protection to all Clean Mic IIR biquads, DC blocker, and 3-band envelopes to prevent x86/x64 subnormal FPU stalls during silence, plus a zero-interpolation 1:1 sample-rate fast path in `PushMicSamples`.
  - Added immediate `paused_` atomic gating inside WASAPI system/mic callbacks and `mixer.Clear()` on pause/resume so stale pre-pause mic audio never bleeds after unpausing.
  - Added zero-`memmove` audio FIFO clear when drained and automatic cleanup of empty 0-byte files in `AsyncWriter` if stopped before receiving a keyframe.
  - Scoped AMD AMF `ENABLE_VBAQ` to non-CQP modes to avoid wasted shader overhead on Polaris/RX 580 and newer GPUs.
  - Upgraded `ExtractAudioWaveformPeaks` with adaptive full-length sampling (>3 min recordings seek evenly across all timeline bins instead of stopping at ~85 seconds).
  - Enforced HTTPS-only update URLs and a 256 MB download size cap in `updater.cpp`.

## v2.4.0
- **Minimal Studio UI Redesign (`src/ui/d2d_renderer.h/.cpp`, `src/app/win32_ui.cpp`, `src/ui/trim_studio.cpp`, `src/ui/status_overlay.cpp`, `src/ui/d2d_dropdown.cpp`, `src/ui/ui_utils.h`):**
  - Switched palette to neutral dark charcoal (`#121418` / `#1A1D23`) with crisp 1px hairline borders (`#2C303A`) and warm amber/gold (`#F5A623`) primary highlights.
  - Replaced the left navigation sidebar with a top **Transport Capsule** (live timer + REC/Stop + Pause always accessible from any tab) and a horizontal **Segmented Tab Bar** (`Record` | `Clips` | `Settings`) with smooth sliding pill animation.
  - Rebuilt the Record workspace into a compact single-row Source Strip, larger edge-to-edge Live Preview stage, and symmetrical side-by-side **Game Audio** and **Microphone** mixer channels.
  - Updated **Trim Studio** with timeline tick marks, warm amber trim brackets and dual-grip handles, capped white playhead needle, and amber `Save Trim` primary CTA.

## v2.3.1
- **Audio Pipeline Hardening & Zero-Alloc Multi-Track (`src/audio/audio_mixer.h`, `src/mux/async_writer.h/.cpp`, `src/app/recorder_engine.cpp`):**
  - Fixed a consumer/control-thread data race in `AudioMixer::Clear()` on `lastMicOut_` and added `NotifyMuted()` to reset gate state cleanly while muted.
  - Added `freeGameAudioBufs_` and `freeMicAudioBufs_` lock-free SPSC recycling pools in `AsyncWriter` so Separate Audio Tracks no longer heap-allocate on real-time WASAPI threads.
  - Reset the live bitrate sampling window on resume from Pause so Mbps telemetry stays accurate.
- **Trim Studio & Clips Performance/UX (`src/mux/quick_trim.h/.cpp`, `src/ui/trim_studio.cpp`, `src/app/win32_ui.cpp`):**
  - Added `useGpuScaler` flag to `VideoFramePreviewer::Open()` and disabled D3D11 device/shader creation for one-shot 128x72 Clips thumbnails.
  - Upgraded `ClipAudioPlayer` with QPC-extrapolated `IAudioClock::GetPosition` polling (~40 ms cadence), first-frame PTS origin alignment, and WASAPI EOF buffer draining (no last-100ms cutoff).
  - Fixed Trim Studio loop-wraparound anchor reset and added `I` (set Start), `O` (set End), `Home`, and `End` shortcuts.
  - Added 3-way hotkey conflict detection (Record/Pause/Mic), disk thumbnail cache pruning (capped at 200 files), footer Mic hotkey badge, and one-click live Mic Mute toggle on the Audio Mixer.

## v2.3.0
- **Lock-Free AudioMixer & 3-Band Spectral Clean Mic (`src/audio/audio_mixer.h`):**
  - Replaced `std::mutex` + `std::deque` with a lock-free power-of-two SPSC ring buffer (32,768 floats, zero locks and zero heap allocations on WASAPI Pro Audio threads).
  - Upgraded Clean Mic DSP with a 3-band spectral crossover (Low < 250 Hz, Mid 250–3500 Hz, High > 3500 Hz), adaptive noise-floor tracking for PC fans, and high-frequency transient attenuation for mechanical keyboard clicks.
- **Multi-Track Audio & Global Mic Mute / Push-to-Talk (`src/mux/async_writer.h/.cpp`, `src/app/recorder_engine.h/.cpp`, `src/app/settings.h/.cpp`, `src/ui/status_overlay.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added optional **Separate Audio Tracks** recording (Track 1: Mixed Audio, Track 2: Game Audio, Track 3: Microphone) inside MP4 and MKV.
  - Added rebindable **Mic Mute / Push-to-Talk** hotkey (default `F10`) with a live `MUTE` badge on the Direct2D Status Overlay.
  - Added live **Mbps** encoder bitrate telemetry to the Recording Deck.
- **Trim Studio & Clips Upgrades (`src/mux/quick_trim.h/.cpp`, `src/ui/trim_studio.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Synced Trim Studio video playback to hardware `IAudioClock::GetPosition` for drift-free A/V playback.
  - Added a D3D11 GPU YUV420P/NV12-to-BGRA preview scaler (with automatic CPU fallback), Left/Right arrow frame stepping, and non-destructive **Save Copy**.
  - Added disk-persisted Clips thumbnails in `%LOCALAPPDATA%\RecBai\thumbs` keyed by path hash and `FILETIME` for instant startup loading.
- **Automated CMake/CTest CI (`CMakeLists.txt`, `tests/recbai_tests.cpp`, `.github/workflows/release.yml`):**
  - Added `RecBaiTests` C++20 unit test target and wired `ctest` into GitHub Actions before release packaging.

## v2.2.2
- **Fixed Headphone Microphone Buzzing & Hum (`src/audio/audio_mixer.h`, `src/audio/wasapi_capture.cpp`, `src/app/recorder_engine.cpp`):**
  - Added an 85 Hz 2nd-order Butterworth high-pass filter plus 60 Hz and 120 Hz mains hum notch filters in `AudioMixer::ProcessCleanMic` applied before RMS/AGC detection so electrical buzz never holds the noise gate open or gets amplified.
  - Added always-on DC offset blocking even when Clean Mic is set to `Off`, per-sample smoothed gate/AGC transitions (eliminating 100 Hz block-boundary zipper noise), and smooth exponential decay on brief mic FIFO clock-drift underruns.
  - Increased the WASAPI microphone capture buffer to at least 20 ms (`std::max(200'000, defaultPeriod * 2)`) to prevent USB and headset mic driver buffer underruns.

## v2.2.1
- **Build & MSVC Compile Fixes (`src/ui/d2d_renderer.h`, `src/mux/quick_trim.cpp`, `src/capture/dxgi_capture.cpp`, `src/gpu/d3d_context.cpp`, `src/ui/trim_studio.cpp`, `src/ui/ui_utils.h`):**
  - Added missing `theme::LerpColor` helper in `d2d_renderer.h`.
  - Added `<mmreg.h>` and inline `kSubFormatIeeeFloat` GUID in `quick_trim.cpp` to prevent MSVC compile/linker errors on `WAVEFORMATEXTENSIBLE` / `KSDATAFORMAT_SUBTYPE_IEEE_FLOAT`.
  - Added missing `<algorithm>` and `<cstdio>` standard headers across capture, GPU, and UI files.
- **Trim Studio Concurrency, Audio & Dead-Code Fixes (`src/mux/quick_trim.h/.cpp`, `src/ui/trim_studio.h/.cpp`):**
  - Serialized `ClipAudioPlayer::Start()` / `Stop()` with `lifecycleMutex_`, stopped demuxing immediately past `endSec`, used `extended_data`, and mapped mono/stereo cleanly to front L/R without blasting LFE/surround channels.
  - Made `playheadSec_` and `audioMuted_` atomic, guarded loop restarts with `playGen_` to eliminate stop/loop races, prevented waveform starvation when pressing Play immediately, and removed dead `kPlaybackTimerId` / `WM_TIMER` code.
- **Clips Library Clipping, Performance & Animation Polish (`src/ui/d2d_renderer.h/.cpp`, `src/ui/status_overlay.cpp`, `src/app/win32_ui.cpp`, `src/ui/ui_utils.h`):**
  - Added `D2dRenderer::PushClip`/`PopClip` to stop smooth-scrolling clip rows from bleeding outside `clipsListRc`, gated clip hit-testing to `clipsListRc`, synced scrollbar thumb movement to `animClipsScroll`, and cached `thumbClipGeom_` to eliminate per-frame COM allocations.
  - Tightened the Clips toolbar layout so nothing truncates at the 840 DIP minimum width, completed `GetFocusableOrder` for all new buttons, added `WM_SIZE` handling to `StatusOverlay`, stopped animations and trimmed GPU thumbnail bitmaps on hide/minimize, and removed dead GDI color constants and unused renderer methods.

## v2.2.0
- **Direct2D Status Overlay & Corner Picker (`src/ui/status_overlay.h/.cpp`, `src/app/settings.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Rebuilt `StatusOverlay` in Direct2D 1.1 + DirectWrite (removing the last GDI window and `overlayFont`) with a subtle pulsing glow around the REC dot.
  - Added a 4-corner selector (`Top-Left`, `Top-Right`, `Bottom-Left`, `Bottom-Right`) persisted in `recbai.ini` and accessible in both the Record Automations card and Settings tab.
- **Trim Studio Audio Playback & Sequential Decoding (`src/mux/quick_trim.h/.cpp`, `src/ui/trim_studio.h/.cpp`):**
  - Added `VideoFramePreviewer::SeekAndDecode` and `DecodeNextFrame` so Trim Studio plays sequentially at ~30 FPS without re-seeking to a keyframe on every tick.
  - Added `ClipAudioPlayer` (FFmpeg + WASAPI shared-mode audio renderer) synced to Trim Studio playback with a Mute toggle button (`M` shortcut).
- **Persistent Clips Thumbnail Cache, Sorting & Bulk Delete (`src/app/win32_ui.cpp`, `src/ui/d2d_renderer.h/.cpp`):**
  - Added an in-memory thumbnail and duration cache keyed by file path and `FILETIME` so switching tabs never re-decodes unchanged clips.
  - Added `Sort: Newest / Largest / Longest` sorting, per-row Fluent checkboxes, `Select` / `Clear`, and `Delete (N)` bulk delete.
- **60 FPS Animations & Polish (`src/ui/d2d_renderer.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added an auto-stopping 60 FPS animation timer for sliding toggle switches, gliding sidebar indicator pill, smooth Clips list scrolling, breathing REC button pulse, and VU meter peak-hold pips.

## v2.1.9
- **Hardware AV1 Capability Probe (`src/encode/encoder_factory.h/.cpp`, `src/encode/amf_encoder.cpp`, `src/app/win32_ui.cpp`):**
  - Added `IsHardwareCodecSupported` to probe the active encoder GPU at startup and whenever switching GPUs via the header GPU pill.
  - Automatically disabled the `AV1` codec button (skipped in Tab focus order and click handling) when hardware AV1 encoding is unavailable, and fell back saved AV1 selections to HEVC.

## v2.1.8
- **Fixed `0xC0000005` Crash on First Window Capture / Live Preview Frame (`src/capture/wgc_capture.cpp`):**
  - Fixed a use-after-move null pointer dereference in `WgcCapture::AcquireFrame` where `latest.SystemRelativeTime().count()` was called after `currentFrame_ = std::move(latest);`, replacing it with `currentFrame_.SystemRelativeTime().count()`.

## v2.1.7
- **Fixed Auto-Close Crash When Turning On Live Preview in Window Mode (`src/main.cpp`, `src/app/win32_ui.cpp`, `src/ui/d2d_renderer.cpp`, `src/capture/wgc_capture.cpp`, `src/app/recorder_engine.cpp`):**
  - Switched UI thread initialization in `main.cpp` from `CoInitializeEx` to `winrt::init_apartment(single_threaded)` so WinRT `Windows.Graphics.Capture` APIs are properly initialized on the UI thread, and added `SetUnhandledExceptionFilter` crash logging to `recbai.log`.
  - Isolated WGC Live Preview onto its own dedicated `D3DContext` (transferred to Direct2D via DXGI shared-handle `IDXGIKeyedMutex`) and switched `D2dRenderer` to `D2D1_FACTORY_TYPE_MULTI_THREADED` so WGC's `CreateFreeThreaded` background thread never races against Direct2D rendering.
  - Skipped fire-and-forget `GraphicsCaptureAccess::RequestAccessAsync` on STA threads and added `catch(...)` guards across `WgcCapture` and `RecorderEngine::WorkerMain`.

## v2.1.6
- **Fixed Window Mode Capture for Discord & Maximized Apps (`src/util/window_finder.cpp`, `src/app/recorder_engine.cpp`, `src/app/win32_ui.cpp`, `src/gpu/color_convert.h/.cpp`, `src/capture/wgc_capture.cpp`):**
  - Updated `IsWindowBorderlessFullscreen` to read `DWMWA_EXTENDED_FRAME_BOUNDS` and exclude maximized captioned windows (`IsZoomed` + `WS_CAPTION`) so maximized Discord/browser windows are not misclassified as borderless fullscreen.
  - Always attempt `WgcCapture::InitializeForWindow` first in Window Mode recording and Live Preview for non-minimized windows instead of skipping WGC on fullscreen/maximized windows.
  - Added live GPU window cropping (`srcX`, `srcY`, `srcW`, `srcH`) in `ColorConverter::Convert` and the sharpened downscale shader so Window Mode monitor fallbacks (e.g. Discord running as Administrator or anti-cheat games) still record only the selected window bounds in VRAM.
  - Switched minimized window restore to non-blocking `ShowWindowAsync` with a 200 ms restore wait and added `DWMWA_CLOAKED` logging to `WgcCapture::InitializeForWindow`.

## v2.1.5
- **Critical Video, Encoder & Muxer Bug Fixes:**
  - `ColorConverter`: Bound `downscaleCb_` to `VSSetConstantBuffers(0, 1, &cbPtr)`, checked `D3D11_BIND_SHADER_RESOURCE` before creating SRVs, and reset `downscaleReady_`/`downscaleFailed_` on re-initialization.
  - `AsyncWriter`: Replaced single `reusableVideoBuf` with an 8-slot `AVBufferRef*` ring that verifies `av_buffer_is_writable()` before reuse so queued interleaved packets are never overwritten in place.
  - `NvencEncoder`: Expanded `kBitstreamSlots` to 4, set `zeroReorderDelay = 0` when B-frames are enabled, properly queued `NV_ENC_ERR_NEED_MORE_INPUT` slots, and sent `NV_ENC_PIC_FLAG_EOS` before draining buffered B-frames on `Flush()`.
  - `RecorderEngine` & `AudioMixer`: Passed live mic format into `PushMicSamples` to eliminate the mic resampler startup race and added an early error return if Window Mode monitor fallback fails D3D11 reinitialization.
- **UI Glitch Fixes & Code Cleanup:**
  - `win32_ui.cpp`: Tracked `previewedGameHwnd`/`previewedGameFullscreen` separately from `detectedGameHwnd`, re-probed on `CaptureResult::Closed` in Active Game mode, skipped hidden-tray stats string formatting/repaints, and deduplicated session stop cleanup into `FinalizeStoppedSession`.
  - `TrimStudio`, `InfoDialog`, & `quick_trim.cpp`: Marked `previewDirty_ = true` on `D2DERR_RECREATE_TARGET`, added atomic cancellation to `ExtractAudioWaveformPeaks`, added `TrackMouseEvent(TME_LEAVE)` + `WM_MOUSELEAVE` to both dialogs, and removed dead settings/dialog fields.

## v2.1.4
- **Video & Recording Quality Optimization (`src/util/clock.h`, `src/capture/dxgi_capture.cpp`, `src/capture/wgc_capture.cpp`, `src/encode/nvenc_encoder.h/.cpp`, `src/gpu/color_convert.h/.cpp`):**
  - Switched DXGI and WGC frame timestamps to compositor hardware presentation timestamps (`LastPresentTime` and `SystemRelativeTime`) with QPC bounds validation for smoother high-FPS pacing.
  - Enabled 2 B-frames (`frameIntervalP = 3`) on NVIDIA NVENC at 30–60 FPS for H.264/HEVC with monotonic DTS tracking and automatic P-only fallback on older Pascal GPUs.
  - Added a D3D11 sharpened area-downscale pixel shader in `ColorConverter` when recording below native resolution so HUD text and crosshairs stay crisp.
- **Lightweight Runtime & Memory Efficiency (`src/ui/d2d_renderer.h/.cpp`, `src/app/win32_ui.cpp`, `src/util/window_finder.h/.cpp`, `src/capture/game_watcher.h/.cpp`, `src/mux/async_writer.cpp`, `CMakeLists.txt`):**
  - Added `D2dRenderer::SuspendForHidden()` to release swap-chain backbuffers and call `IDXGIDevice3::Trim()` when RecBai is hidden to the system tray.
  - Bypassed `layoutCache_` for rapidly updating timer, telemetry, status, storage, and volume readouts to prevent every-16-second cache flushes.
  - Replaced 250 ms polling in `GameCaptureSource` with a lightweight `SetWinEventHook` foreground/minimize epoch counter.
  - Reused a persistent `AVBufferRef` in `AsyncWriter` to eliminate per-frame `av_new_packet` allocations and enabled MSVC Release `/GL` + `/LTCG` + `/OPT:REF` + `/OPT:ICF`.

## v2.1.3
- **Hid RecBai UI in Active Game & Window Modes (`src/ui/ui_utils.h`, `src/app/win32_ui.cpp`, `src/ui/d2d_dropdown.cpp`, `src/ui/info_dialogs.cpp`, `src/ui/trim_studio.cpp`):**
  - Applied `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)` (with `WDA_MONITOR` fallback on older Windows 10 builds) to the RecBai main window and all owned popups whenever Active Game or Window mode is selected, preventing RecBai's UI from appearing over the game in Live Preview or recorded video.
  - Updated Active Game Live Preview to capture windowed games directly via `WgcCapture::InitializeForWindow` (so the Windows taskbar is excluded too), falling back to monitor DXGI capture for fullscreen/anti-cheat games with live 1-second game re-detection.

## v2.1.2
- **Fixed Window Mode `CreateForWindow (0x80070057)` on Valorant & Anti-Cheat Games (`src/app/recorder_engine.cpp`, `src/capture/wgc_capture.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added automatic monitor-level DXGI Desktop Duplication fallback (with Optimus display-adapter switching and `WgcCapture::InitializeForMonitor` secondary fallback) whenever `CreateForWindow` is blocked by anti-cheat (Riot Vanguard) or fails on fullscreen/minimized windows.
  - Added the same automatic monitor fallback to Window Mode Live Confidence Preview so previewing Valorant works without errors.
  - Canonicalized target HWNDs with `GetAncestor(hwnd, GA_ROOT)` and stopped aborting Window Mode when UIPI blocks `ShowWindow(SW_RESTORE)` on elevated/protected games.

## v2.1.1
- **Fixed Game & Window Detection (`src/util/game_detect.h`, `src/util/window_finder.h/.cpp`):**
  - Fixed Valorant and other fullscreen/anti-cheat games disappearing when Alt-Tabbed or minimized (`IsIconic` windows now read `GetWindowPlacement` normal bounds instead of being dropped).
  - Handled Riot Vanguard `OpenProcess` access denials gracefully using window class (`UnrealWindow`) and trimmed title matching (`"VALORANT  "` -> `"VALORANT"`), while explicitly excluding launchers like Riot Client, Steam, and browsers.
  - Allowed owned top-level windows with hidden owners or `WS_EX_APPWINDOW` and sorted detected games to the top of the Window picker.
- **Hardened Active Game Capture (`src/capture/game_watcher.h/.cpp`, `src/app/win32_ui.cpp`):**
  - Added per-monitor DXGI output resolution (`ResolveOutputIndexForWindow`) so games on secondary monitors are captured on the right display.
  - Added 3-second WGC failure cooldown with immediate DXGI fallback when anti-cheat blocks WGC, preventing 250 ms retry stutter or stale-window capture.
  - Displayed the live detected game in Active Game mode (`Detected: VALORANT`), enabled the Refresh button in Active Game mode, auto-refreshed on window focus, and fixed auto-naming when starting via the mouse.

## v2.1.0
- **Native Direct2D Review & Trim Studio (`src/ui/trim_studio.h/.cpp`):** Replaced legacy Win32/GDI trim controls with a pure Direct2D studio featuring a dual-thumb Start/End range timeline, async FFmpeg audio amplitude waveform bars, 15 FPS in-window playback, and inline Direct2D Name/Start/End editing.
- **Direct2D Info Dialogs & Modular UI (`src/ui/info_dialogs.h/.cpp`, `src/ui/status_overlay.h/.cpp`, `src/ui/ui_utils.h`):** Upgraded About and What's New to Direct2D and split the UI into focused modules.
- **Clips Library Thumbnails, Durations & Search:** Added an async background thumbnail/duration worker (`ExtractVideoThumbnailAndDuration`), 16:9 Direct2D thumbnails with duration badges, and a live search filter bar.
- **Cross-GPU Multi-Monitor Live Preview:** Added `IDXGIKeyedMutex` shared-handle cross-adapter transfer (with CPU staging fallback) so 15 FPS Live Confidence Preview works on displays attached to secondary GPUs.
- **True Folder Picker:** Switched output directory selection to `IFileOpenDialog` (`FOS_PICKFOLDERS`).
- **Tunable Clean Mic & Mic Boost:** Added 3-step Clean Mic modes (`Off`, `Light`, `Strong`) and `+0 / +6 / +12 dB` mic pre-boost in `AudioMixer`, `RecorderEngine`, and the Audio Mixer card.
- **Keyboard Navigation & Shortcuts:** Added `Ctrl+1/2/3` tab switching, `Tab`/`Shift+Tab` Fluent focus rings, `Space`/`Enter` activation, and `Left`/`Right` arrow slider stepping.

## v2.0.0
- Rebuilt the main interface using **Pure Win32 + Direct2D 1.1 / Direct3D 11 + DirectWrite** (`src/ui/d2d_renderer.h/.cpp` and `src/ui/d2d_dropdown.h/.cpp`) with DXGI flip-model presentation, Fluent Dark Mica Alt styling, vector icons, smooth GPU sliders, segmented LED VU meters, and borderless Direct2D dropdowns.
- Added a **Left Navigation Sidebar** with dedicated **Record**, **Clips Library** (Play, Trim, Delete, live folder refresh), and **Settings** tabs plus live drive free-space monitoring.
- Added an on-demand **Zero-Copy Live Confidence Preview** (15 FPS D3D11-to-D2D1 texture copy on the primary display adapter, off by default, automatically stopped during recording or minimize).
- Updated persisted resizable window geometry (`920x612` default, `840x584` min) with full Per-Monitor DPI v2 scaling.

## v1.0.59
- Fixed `IDXGIKeyedMutex::AcquireSync` timeout handling (`!= S_OK`) and surface validation in Optimus shared-handle NVENC transfer.
- Fixed Unicode filename size checks and cleanup in `LosslessTrimVideo` using UTF-16 Windows file APIs (`GetFileAttributesExW` / `DeleteFileW`).
- Raised `VideoFramePreviewer` decode limit to 1000 frames with 4 decoder threads and signed `ptrdiff_t` row strides so high-FPS (120–165 FPS) videos scrub smoothly across 5-second GOPs.
- Fixed DXGI Desktop Duplication self-conflict on `GameCaptureSource::SwitchToDxgi` and cleared cached `ColorConverter` input views on `AccessLost` recovery.
- Added FFmpeg allocation null-checks in `AsyncWriter`, disk-write verification in `updater.cpp`, and a 2 MB startup size cap for `recbai.log`.
- Added `Tab`/`Enter`/`Esc` keyboard navigation, preview failure fallback text, thread-safe HWND capture, and monitor work-area clamping for Review & Trim, About, and What's New popups.

## v1.0.58
- Removed **Copy**, **Per-Game Auto-Profiles**, and **Save Game Profile** from the UI, Review & Trim popup, settings, and helper code, and tightened the More panel height.

## v1.0.57
- Deferred the post-recording **Review & Trim** popup when RecBai is in the background or minimized so it never interrupts games, and automatically open it as soon as you switch back to RecBai.

## v1.0.56
- Fixed the **Review & Trim** popup opening behind borderless fullscreen games (such as Geometry Dash) by giving it `WS_EX_TOPMOST`, attaching foreground input on activation, centering on the recorded monitor, and retrying duration probes briefly if antivirus locks the new file.

## v1.0.55
- Upgraded **Quick-Trim** into a full **Review & Trim** popup (also toggleable via **Review & Trim Popup After Recording** in More, off by default):
  - Added live FFmpeg frame-scrubbing video preview (BT.709 YUV/NV12 to BGRA scaled preview, zero extra DLLs).
  - Added inline filename renaming, custom editable Start/End timestamp inputs (`SS.d`, `MM:SS.d`, `HH:MM:SS.d`), and replace-original lossless trim.
  - Added one-click **Copy** and **Delete** buttons directly inside the review popup.

## v1.0.54
- Added zero-memcpy DXGI shared-handle (`IDXGIKeyedMutex`) transfer for Optimus hybrid laptops with automatic 2-slot staging fallback.
- Added Windows 11 WGC dirty-region tracking (`DirtyRegionMode::ReportOnly`) to skip encoding static window frames.
- Added lock-free SPSC buffer recycling pools in `AsyncWriter`, `WasapiCapture`, and all hardware encoders to eliminate per-frame heap allocations.
- Added bounded `ID3D11VideoProcessorInputView` caching for persistent textures in `ColorConverter`.
- Upgraded NVIDIA NVENC headers to SDK 13.0 (`n13.0.19.1`) with backward-compatible HEVC bit-depth configuration.
- Added **Per-Game Auto-Profiles** (`[Profile:<exe>]` in `recbai.ini` with a **Save Game Profile** button in More) to automatically apply per-game Codec, Size, FPS, Quality %, and Auto-Stop settings.
- Removed **Game Audio Only (Per-App)** and **Start with Windows** from the UI, settings, and WASAPI backend.

## v1.0.53
- Fixed the In-Game Status Overlay appearing in recorded video by applying `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)` after window creation and re-verifying it whenever the overlay is shown.

## v1.0.52
- Fixed auto-stop telemetry summary being immediately overwritten by idle status text.
- Fixed `WM_DESTROY` shutdown order so owned popups are destroyed before GDI fonts and brushes.
- Fixed async NVENC Optimus surface recreation race and slot index advancement on encode errors.
- Fixed Quick-Trim button disabling while muxing, cleaned up empty files on trim failure, and tightened leading audio cutoff to 5 ms.
- Added mid-stream abort checks to the GitHub updater download loop and routed all DXGI, WGC, D3D11, and ColorConverter errors to `recbai.log`.
- Removed unused 10-bit HEVC, Split-Audio MKV, and helper dead code and deduplicated MFT stream info and DXGI adapter loops.

## v1.0.51
- Added **Auto-Naming by Active Game or Window** so recordings automatically use the detected game or window name as the filename prefix.
- Added **Lossless Quick-Trim** (`Trim` button) using FFmpeg stream copy (`+faststart` MP4 / MKV) with Start/End sliders and zero re-encoding.
- Added **Native WGC Frame-Rate Pacing** (`GraphicsCaptureSession::MinUpdateInterval` on Windows 11) so the OS throttles frame delivery directly to the selected FPS.

## v1.0.50
- Removed the **Replay** and **Clip Key** controls from the More panel and tightened the panel height.
- Expanded the **What's New** popup to display the 5 most recent updates.

## v1.0.49
- Optimized audio latency and A/V sync for rhythm games (such as Geometry Dash):
  - Switched WASAPI capture to hardware `pu64QPCPosition` timestamps (with start-of-packet fallback) and halved the capture buffer period to `10 ms`.
  - Preserved pre-keyframe audio packets in `AsyncWriter` and added sub-millisecond sample trimming on chunks straddling the first video frame.
  - Tightened A/V sync lock to `5 ms` initial alignment and bidirectional drift correction (`+15 ms` gap pad / `-20 ms` lag trim), plus a `100 ms` mic FIFO cap.

## v1.0.48
- Removed the Windows yellow capture border when recording by using borderless DXGI Desktop Duplication for borderless-fullscreen games and Windows 10, and requesting `GraphicsCaptureAccessKind::Borderless` for WGC on Windows 11.
- Shrunk the top-right In-Game Status Overlay badge to a compact `98x22` px pill with a smaller semibold font.

## v1.0.47
- Fixed async NVENC input resource unmapping timing and added a 2-slot Optimus upload texture ring so in-flight frames are never overwritten.
- Replaced detached Replay clip thread with a joinable thread to prevent use-after-free on app exit.
- Guarded `audioclientactivationparams.h` for older Windows 10 SDK compatibility.
- Fixed In-Game Status Overlay corner rendering on Windows 11 DWM and multi-monitor placement for Game/Window modes.
- Enabled **Copy** while Replay Buffer is running, checked all 3 hotkey pairs for collisions, and cleaned up Replay stop status text.

## v1.0.46
- Added **Instant Replay Buffer** (`15s`, `30s`, `60s` RAM-only clip mode) with a configurable **Clip Key** (default `F10`) and one-click **Save Clip** action.
- Added **Dual-Monitor Display Picker** in Entire Screen mode with automatic adapter and output routing.
- Added **Per-App Game Audio Only** capture via Windows 10/11 WASAPI Process Loopback (`ActivateAudioInterfaceAsync`) with automatic fallback.
- Added **Click-Through In-Game Status Overlay** (`WDA_EXCLUDEFROMCAPTURE`) displaying live `REC`, `REPLAY`, or `PAUSED` state without appearing in recorded videos.
- Upgraded NVIDIA NVENC with a **2-slot Async Bitstream Ring** (`enableEncodeAsync` + Win32 completion events) for smoother 144/165 FPS encoding.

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

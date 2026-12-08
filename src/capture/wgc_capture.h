#pragma once

#include "capture/capture_source.h"
#include "gpu/d3d_context.h"

#include <Windows.h>
#include <wrl/client.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>

namespace fr {

// Window, borderless-game, and monitor capture via Windows.Graphics.Capture (free-threaded frame pool).
class WgcCapture final : public ICaptureSource {
public:
    struct CallbackState {
        std::mutex mutex;
        std::condition_variable cv;
        bool hasPendingFrame = false;
        std::atomic<bool> closed{false};
    };

    ~WgcCapture() override;

    static bool SupportsBorderless() noexcept;

    bool InitializeForWindow(D3DContext& gpu, HWND hwnd, bool captureCursor = true, uint32_t targetFps = 0);
    bool InitializeForMonitor(D3DContext& gpu, HMONITOR hMon, bool captureCursor = true, uint32_t targetFps = 0);

    CaptureResult AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) override;
    void ReleaseFrame() override;
    bool Recreate() override;

    uint32_t Width() const noexcept override { return width_.load(std::memory_order_relaxed); }
    uint32_t Height() const noexcept override { return height_.load(std::memory_order_relaxed); }
    const char* Name() const noexcept override {
        return monitorMode_ ? "Windows.Graphics.Capture (Monitor)" : "Windows.Graphics.Capture";
    }

private:
    bool InitializeFromItem();
    void Stop();

    D3DContext* gpu_ = nullptr;
    HWND hwnd_ = nullptr;
    HMONITOR hMon_ = nullptr;
    bool monitorMode_ = false;
    bool captureCursor_ = true;
    uint32_t targetFps_ = 0;
    bool dirtyRegionActive_ = false;
    bool hasDeliveredFirstFrame_ = false;

    std::atomic<uint32_t> width_{0};
    std::atomic<uint32_t> height_{0};
    std::shared_ptr<CallbackState> cbState_;

    winrt::Windows::Graphics::Capture::GraphicsCaptureItem item_{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool framePool_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session_{nullptr};
    winrt::Windows::Graphics::SizeInt32 poolSize_{0, 0};

    winrt::event_token frameArrivedToken_{};
    winrt::event_token closedToken_{};

    winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame currentFrame_{nullptr};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> currentTexture_;
};

}  // namespace fr

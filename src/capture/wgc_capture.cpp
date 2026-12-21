#include "capture/wgc_capture.h"
#include "util/clock.h"
#include "util/logger.h"

#include <dwmapi.h>
#include <objbase.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.DirectX.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>

namespace fr {
namespace {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;

}  // namespace

bool WgcCapture::SupportsBorderless() noexcept {
    try {
        return winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
            L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired");
    } catch (...) {
        return false;
    }
}

WgcCapture::~WgcCapture() {
    Stop();
}

void WgcCapture::Stop() {
    ReleaseFrame();

    if (framePool_ && frameArrivedToken_) {
        try { framePool_.FrameArrived(frameArrivedToken_); } catch (...) {}
        frameArrivedToken_ = {};
    }
    if (item_ && closedToken_) {
        try { item_.Closed(closedToken_); } catch (...) {}
        closedToken_ = {};
    }
    if (session_) {
        try { session_.Close(); } catch (...) {}
        session_ = nullptr;
    }
    if (framePool_) {
        try { framePool_.Close(); } catch (...) {}
        framePool_ = nullptr;
    }
    item_ = nullptr;
    cbState_.reset();
}

bool WgcCapture::InitializeFromItem() {
    if (!gpu_ || !item_) return false;

    poolSize_ = item_.Size();
    if (poolSize_.Width <= 0 || poolSize_.Height <= 0) {
        LogLine("WARN", "WgcCapture: Capture target has zero dimensions.");
        return false;
    }

    width_.store(static_cast<uint32_t>(poolSize_.Width), std::memory_order_relaxed);
    height_.store(static_cast<uint32_t>(poolSize_.Height), std::memory_order_relaxed);

    framePool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
        gpu_->WinRTDevice(),
        wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized,
        2,
        poolSize_);

    session_ = framePool_.CreateCaptureSession(item_);

    try {
        if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) {
            session_.IsCursorCaptureEnabled(captureCursor_);
        }
    } catch (...) {}

    try {
        if (SupportsBorderless()) {
            static std::once_flag sBorderlessAccessOnce;
            std::call_once(sBorderlessAccessOnce, []() {
                try {
                    if (!winrt::Windows::Foundation::Metadata::ApiInformation::IsMethodPresent(
                            L"Windows.Graphics.Capture.GraphicsCaptureAccess", L"RequestAccessAsync")) {
                        return;
                    }
                    APTTYPE aptType = APTTYPE_CURRENT;
                    APTTYPEQUALIFIER aptQual = APTTYPEQUALIFIER_NONE;
                    const bool isSta = SUCCEEDED(CoGetApartmentType(&aptType, &aptQual)) &&
                                       (aptType == APTTYPE_STA || aptType == APTTYPE_MAINSTA);
                    if (!isSta) {
                        (void)wgc::GraphicsCaptureAccess::RequestAccessAsync(
                            wgc::GraphicsCaptureAccessKind::Borderless).get();
                    } else {
                        std::thread([]() {
                            winrt::init_apartment(winrt::apartment_type::multi_threaded);
                            try {
                                (void)wgc::GraphicsCaptureAccess::RequestAccessAsync(
                                    wgc::GraphicsCaptureAccessKind::Borderless).get();
                            } catch (...) {}
                            winrt::uninit_apartment();
                        }).join();
                    }
                } catch (...) {}
            });
            session_.IsBorderRequired(false);
        }
    } catch (...) {}

    if (targetFps_ > 0) {
        if constexpr (requires(wgc::GraphicsCaptureSession s, winrt::Windows::Foundation::TimeSpan ts) {
                          s.MinUpdateInterval(ts);
                      }) {
            try {
                if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                        L"Windows.Graphics.Capture.GraphicsCaptureSession", L"MinUpdateInterval")) {
                    const int64_t ticks = 9'500'000LL / static_cast<int64_t>(targetFps_);
                    session_.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{ticks});
                }
            } catch (...) {}
        }
    }

    if constexpr (requires(wgc::GraphicsCaptureSession s) {
                      s.DirtyRegionMode(wgc::GraphicsCaptureDirtyRegionMode::ReportOnly);
                  }) {
        try {
            if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                    L"Windows.Graphics.Capture.GraphicsCaptureSession", L"DirtyRegionMode")) {
                session_.DirtyRegionMode(wgc::GraphicsCaptureDirtyRegionMode::ReportOnly);
                dirtyRegionActive_ = true;
            }
        } catch (...) {}
    }

    auto state = cbState_;
    closedToken_ = item_.Closed([state](auto&&, auto&&) {
        state->closed.store(true, std::memory_order_release);
        state->cv.notify_all();
    });

    frameArrivedToken_ = framePool_.FrameArrived([state](auto&&, auto&&) {
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->hasPendingFrame = true;
        }
        state->cv.notify_one();
    });

    session_.StartCapture();
    return true;
}

bool WgcCapture::InitializeForWindow(D3DContext& gpu, HWND hwnd, bool captureCursor, uint32_t targetFps) {
    Stop();

    gpu_ = &gpu;
    hwnd_ = hwnd;
    hMon_ = nullptr;
    monitorMode_ = false;
    captureCursor_ = captureCursor;
    targetFps_ = targetFps;
    dirtyRegionActive_ = false;
    hasDeliveredFirstFrame_ = false;
    cbState_ = std::make_shared<CallbackState>();

    if (!gpu_ || !hwnd_ || !IsWindow(hwnd_)) {
        LogLine("WARN", "WgcCapture: Invalid GPU context or HWND.");
        return false;
    }

    HWND root = GetAncestor(hwnd_, GA_ROOT);
    if (root && IsWindow(root)) {
        hwnd_ = root;
    }

    try {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem,
                                                     IGraphicsCaptureItemInterop>();
        HRESULT hr = interop->CreateForWindow(
            hwnd_,
            winrt::guid_of<wgc::IGraphicsCaptureItem>(),
            winrt::put_abi(item_));
        if (FAILED(hr) || !item_) {
            DWORD cloaked = 0;
            (void)DwmGetWindowAttribute(hwnd_, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
            LogLine("WARN", "WgcCapture: CreateForWindow failed (0x%08X, hwnd=0x%p, iconic=%d, vis=%d, cloaked=%lu).",
                    static_cast<unsigned>(hr), static_cast<void*>(hwnd_),
                    IsIconic(hwnd_) ? 1 : 0, IsWindowVisible(hwnd_) ? 1 : 0,
                    static_cast<unsigned long>(cloaked));
            return false;
        }
        if (!InitializeFromItem()) {
            Stop();
            return false;
        }
        return true;
    } catch (const winrt::hresult_error& err) {
        LogLine("WARN", "WgcCapture: Window WinRT error 0x%08X: %ls",
                static_cast<unsigned>(err.code().value), err.message().c_str());
        Stop();
        return false;
    } catch (...) {
        LogLine("WARN", "WgcCapture: Unexpected exception in InitializeForWindow.");
        Stop();
        return false;
    }
}

bool WgcCapture::InitializeForMonitor(D3DContext& gpu, HMONITOR hMon, bool captureCursor, uint32_t targetFps) {
    Stop();

    gpu_ = &gpu;
    hwnd_ = nullptr;
    hMon_ = hMon;
    monitorMode_ = true;
    captureCursor_ = captureCursor;
    targetFps_ = targetFps;
    dirtyRegionActive_ = false;
    hasDeliveredFirstFrame_ = false;
    cbState_ = std::make_shared<CallbackState>();

    if (!gpu_ || !hMon_) {
        LogLine("WARN", "WgcCapture: Invalid GPU context or HMONITOR.");
        return false;
    }

    try {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem,
                                                     IGraphicsCaptureItemInterop>();
        HRESULT hr = interop->CreateForMonitor(
            hMon_,
            winrt::guid_of<wgc::IGraphicsCaptureItem>(),
            winrt::put_abi(item_));
        if (FAILED(hr) || !item_) {
            LogLine("WARN", "WgcCapture: CreateForMonitor failed (0x%08X).", static_cast<unsigned>(hr));
            return false;
        }
        if (!InitializeFromItem()) {
            Stop();
            return false;
        }
        return true;
    } catch (const winrt::hresult_error& err) {
        LogLine("WARN", "WgcCapture: Monitor WinRT error 0x%08X: %ls",
                static_cast<unsigned>(err.code().value), err.message().c_str());
        Stop();
        return false;
    } catch (...) {
        LogLine("WARN", "WgcCapture: Unexpected exception in InitializeForMonitor.");
        Stop();
        return false;
    }
}

bool WgcCapture::Recreate() {
    if (!gpu_) return false;
    if (monitorMode_) {
        return hMon_ ? InitializeForMonitor(*gpu_, hMon_, captureCursor_, targetFps_) : false;
    }
    return hwnd_ ? InitializeForWindow(*gpu_, hwnd_, captureCursor_, targetFps_) : false;
}

CaptureResult WgcCapture::AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) {
    if (!framePool_ || !cbState_) {
        return CaptureResult::Error;
    }
    if (cbState_->closed.load(std::memory_order_acquire)) {
        return CaptureResult::Closed;
    }

    ReleaseFrame();

    {
        std::unique_lock<std::mutex> lock(cbState_->mutex);
        if (!cbState_->hasPendingFrame) {
            const bool signaled = cbState_->cv.wait_for(
                lock, std::chrono::milliseconds(timeoutMs), [this]() {
                    return cbState_->hasPendingFrame || cbState_->closed.load(std::memory_order_acquire);
                });
            if (cbState_->closed.load(std::memory_order_acquire)) {
                return CaptureResult::Closed;
            }
            if (!signaled) {
                return CaptureResult::Timeout;
            }
        }
        cbState_->hasPendingFrame = false;
    }

    try {
        wgc::Direct3D11CaptureFrame latest{nullptr};
        while (auto next = framePool_.TryGetNextFrame()) {
            if (latest) {
                latest.Close();
            }
            latest = std::move(next);
        }

        if (!latest) {
            return CaptureResult::Timeout;
        }

        const auto contentSize = latest.ContentSize();
        const bool sizeChanged = (contentSize.Width > 0 && contentSize.Height > 0 &&
            (contentSize.Width != poolSize_.Width || contentSize.Height != poolSize_.Height));
        if (dirtyRegionActive_ && hasDeliveredFirstFrame_ && !sizeChanged) {
            if constexpr (requires(wgc::Direct3D11CaptureFrame f) { f.DirtyRegions().Size(); }) {
                try {
                    const auto regions = latest.DirtyRegions();
                    if (regions && regions.Size() == 0) {
                        latest.Close();
                        return CaptureResult::Timeout;
                    }
                } catch (...) {}
            }
        }
        if (sizeChanged) {
            poolSize_ = contentSize;
            width_.store(static_cast<uint32_t>(poolSize_.Width), std::memory_order_relaxed);
            height_.store(static_cast<uint32_t>(poolSize_.Height), std::memory_order_relaxed);
            framePool_.Recreate(
                gpu_->WinRTDevice(),
                wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                2,
                poolSize_);
        }

        auto access = latest.Surface().as<
            ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        const HRESULT hr = access->GetInterface(IID_PPV_ARGS(&currentTexture_));
        if (FAILED(hr) || !currentTexture_) {
            latest.Close();
            return CaptureResult::Error;
        }

        currentFrame_ = std::move(latest);

        D3D11_TEXTURE2D_DESC desc{};
        currentTexture_->GetDesc(&desc);

        const uint32_t activeW = (contentSize.Width > 0)
                                     ? std::min(static_cast<uint32_t>(contentSize.Width), desc.Width)
                                     : desc.Width;
        const uint32_t activeH = (contentSize.Height > 0)
                                     ? std::min(static_cast<uint32_t>(contentSize.Height), desc.Height)
                                     : desc.Height;

        const int64_t nowUs = NowMicroseconds();
        int64_t frameUs = nowUs;
        try {
            const int64_t relTicks100ns = currentFrame_.SystemRelativeTime().count();
            if (relTicks100ns > 0) {
                const int64_t hwUs = relTicks100ns / 10LL;
                if (hwUs <= nowUs + 50'000LL && hwUs >= nowUs - 250'000LL) {
                    frameUs = std::min(hwUs, nowUs);
                }
            }
        } catch (...) {}

        outFrame.texture = currentTexture_.Get();
        outFrame.timestampUs = frameUs;
        outFrame.width = activeW;
        outFrame.height = activeH;
        outFrame.persistentTexture = false;
        hasDeliveredFirstFrame_ = true;
        return CaptureResult::Frame;
    } catch (const winrt::hresult_error& err) {
        LogLine("ERROR", "WgcCapture: AcquireFrame WinRT error 0x%08X: %ls",
                static_cast<unsigned>(err.code().value), err.message().c_str());
        ReleaseFrame();
        return (cbState_ && cbState_->closed.load(std::memory_order_acquire))
                   ? CaptureResult::Closed
                   : CaptureResult::AccessLost;
    } catch (...) {
        LogLine("ERROR", "WgcCapture: Unexpected exception in AcquireFrame.");
        ReleaseFrame();
        return CaptureResult::Error;
    }
}

void WgcCapture::ReleaseFrame() {
    currentTexture_.Reset();
    if (currentFrame_) {
        currentFrame_.Close();
        currentFrame_ = nullptr;
    }
}

}  // namespace fr

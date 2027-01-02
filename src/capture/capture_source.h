#pragma once

#include <d3d11.h>
#include <cstdint>

namespace fr {

enum class CaptureResult {
    Frame,
    Timeout,
    AccessLost,
    Closed,
    Error,
};

struct CapturedFrame {
    ID3D11Texture2D* texture = nullptr;  // Non-owning; valid until ReleaseFrame()
    int64_t timestampUs = 0;             // Monotonic QPC microseconds
    uint32_t width = 0;
    uint32_t height = 0;
    bool persistentTexture = false;      // True when texture is owned across frames (safe to cache input view)
};

class ICaptureSource {
public:
    virtual ~ICaptureSource() = default;

    virtual CaptureResult AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) = 0;
    // Optional post-decimation GPU preparation (e.g. DXGI cursor compositing only for encoded frames).
    virtual void PrepareFrameForEncode(CapturedFrame& /*frame*/) {}
    virtual void ReleaseFrame() = 0;
    virtual bool Recreate() = 0;

    virtual uint32_t Width() const noexcept = 0;
    virtual uint32_t Height() const noexcept = 0;
    virtual const char* Name() const noexcept = 0;
};

}  // namespace fr

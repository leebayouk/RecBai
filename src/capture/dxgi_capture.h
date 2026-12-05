#pragma once

#include "capture/capture_source.h"
#include "gpu/d3d_context.h"

#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>

namespace fr {

// Full-monitor and exclusive-fullscreen capture via DXGI Desktop Duplication.
class DxgiCapture final : public ICaptureSource {
public:
    bool Initialize(D3DContext& gpu, uint32_t outputIndex = 0);

    CaptureResult AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) override;
    void ReleaseFrame() override;
    bool Recreate() override;

    uint32_t Width() const noexcept override { return width_; }
    uint32_t Height() const noexcept override { return height_; }
    const char* Name() const noexcept override { return "DXGI Desktop Duplication"; }

private:
    bool CreateDuplication();

    D3DContext* gpu_ = nullptr;
    uint32_t outputIndex_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;

    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> currentTexture_;
    bool frameAcquired_ = false;
};

}  // namespace fr

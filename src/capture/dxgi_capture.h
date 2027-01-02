#pragma once

#include "capture/capture_source.h"
#include "gpu/d3d_context.h"

#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>

namespace fr {

// Full-monitor and exclusive-fullscreen capture via DXGI Desktop Duplication.
// Uses pure-GPU D3D11 shader alpha-blending for hardware cursor compositing (zero GDI GetDC stalls).
class DxgiCapture final : public ICaptureSource {
public:
    ~DxgiCapture() override { ReleaseFrame(); }

    bool Initialize(D3DContext& gpu, uint32_t outputIndex = 0, bool captureCursor = true);

    CaptureResult AcquireFrame(uint32_t timeoutMs, CapturedFrame& outFrame) override;
    void PrepareFrameForEncode(CapturedFrame& frame) override;
    void ReleaseFrame() override;
    bool Recreate() override;

    uint32_t Width() const noexcept override { return width_; }
    uint32_t Height() const noexcept override { return height_; }
    const char* Name() const noexcept override { return "DXGI Desktop Duplication"; }

private:
    bool CreateDuplication();
    bool EnsureCursorPipeline();
    bool EnsureCursorCanvas(uint32_t width, uint32_t height);
    bool UploadCursorTexture(HCURSOR hCursor);
    void DrawCursorOnCanvas(const CURSORINFO& ci);

    D3DContext* gpu_ = nullptr;
    uint32_t outputIndex_ = 0;
    bool captureCursor_ = true;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    RECT monitorRect_{0, 0, 0, 0};

    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> currentTexture_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cursorCanvas_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> cursorRtv_;

    // Pure-GPU cursor overlay pipeline (compiled once, cached cursor SRV updated only on shape change).
    Microsoft::WRL::ComPtr<ID3D11VertexShader> cursorVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> cursorPs_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> cursorSampler_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> cursorBlend_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cursorTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cursorSrv_;
    uint32_t cursorW_ = 0;
    uint32_t cursorH_ = 0;
    bool cursorPipelineReady_ = false;

    uint32_t canvasW_ = 0;
    uint32_t canvasH_ = 0;
    HCURSOR lastCursor_ = nullptr;
    int cachedHotX_ = 0;
    int cachedHotY_ = 0;
    int64_t lastMouseOnlyUs_ = 0;
    int64_t lastDupWarnUs_ = 0;
    DXGI_FORMAT currentFormat_ = DXGI_FORMAT_UNKNOWN;
    bool frameAcquired_ = false;
};

}  // namespace fr

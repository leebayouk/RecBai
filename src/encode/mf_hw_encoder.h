#pragma once

#include "encode/video_encoder.h"

#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace fr {

// Direct3D 11 hardware encoder backed by Windows Media Foundation hardware MFTs.
// Matches the active GPU via MFTEnum2 (MFT_ENUM_ADAPTER_LUID) with multi-candidate
// and cross-GPU staging fallback for Intel + NVIDIA Optimus laptops.
class MfHwEncoder final : public IVideoEncoder {
public:
    ~MfHwEncoder() override;

    bool Initialize(ID3D11Device* device, const EncodeConfig& config) override;
    bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                     int64_t ptsUs,
                     std::vector<EncodedPacket>& outPackets) override;
    bool Flush(std::vector<EncodedPacket>& outPackets) override;
    bool UpdateBitrate(uint32_t bitrateKbps) override;
    void ForceNextKeyframe() override { forceKeyframe_ = true; }
    const char* Name() const noexcept override { return "Media Foundation Hardware MFT (D3D11)"; }

private:
    void RefreshOutputStreamInfo();
    bool TryInitializeCandidate(IMFActivate* activate, bool useD3dManager);
    bool EnsureStagingTexture(ID3D11Texture2D* srcTex);
    bool ProcessAsyncEvents(std::vector<EncodedPacket>& outPackets, bool waitForNeedInput, bool waitForDrain);
    bool PullSingleOutput(std::vector<EncodedPacket>& outPackets);
    bool DrainSyncOutputs(std::vector<EncodedPacket>& outPackets);

    EncodeConfig config_{};
    bool forceKeyframe_ = false;
    bool mfStarted_ = false;
    bool isAsyncMft_ = false;
    bool useD3dManager_ = true;
    uint32_t pendingNeedInput_ = 0;
    uint64_t framesSubmitted_ = 0;
    UINT resetToken_ = 0;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deviceContext_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> stagingTex_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiManager_;
    Microsoft::WRL::ComPtr<IMFTransform> encoder_;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> eventGen_;
    DWORD inputStreamId_ = 0;
    DWORD outputStreamId_ = 0;
    bool outputProvidesSamples_ = false;
    DWORD outputBufferSize_ = 0;
};

}  // namespace fr

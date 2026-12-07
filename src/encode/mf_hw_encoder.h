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

// Zero-copy Direct3D 11 hardware encoder backed by Windows Media Foundation hardware MFTs.
// Supports both synchronous and asynchronous (IMFMediaEventGenerator) hardware MFTs.
class MfHwEncoder final : public IVideoEncoder {
public:
    ~MfHwEncoder() override;

    bool Initialize(ID3D11Device* device, const EncodeConfig& config) override;
    bool EncodeFrame(ID3D11Texture2D* nv12Texture,
                     int64_t ptsUs,
                     std::vector<EncodedPacket>& outPackets) override;
    bool Flush(std::vector<EncodedPacket>& outPackets) override;
    const char* Name() const noexcept override { return "Media Foundation Hardware MFT (D3D11)"; }

private:
    bool ProcessAsyncEvents(std::vector<EncodedPacket>& outPackets, bool waitForNeedInput, bool waitForDrain);
    bool PullSingleOutput(std::vector<EncodedPacket>& outPackets);
    bool DrainSyncOutputs(std::vector<EncodedPacket>& outPackets);

    EncodeConfig config_{};
    bool mfStarted_ = false;
    bool isAsyncMft_ = false;
    uint32_t pendingNeedInput_ = 0;
    UINT resetToken_ = 0;

    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgiManager_;
    Microsoft::WRL::ComPtr<IMFTransform> encoder_;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> eventGen_;
    DWORD inputStreamId_ = 0;
    DWORD outputStreamId_ = 0;
    bool outputProvidesSamples_ = false;
    DWORD outputBufferSize_ = 0;
};

}  // namespace fr

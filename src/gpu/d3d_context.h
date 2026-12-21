#pragma once

#include "encode/video_encoder.h"

#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <cstdint>
#include <string>
#include <vector>

namespace fr {

struct AdapterInfo {
    uint32_t adapterIndex = 0;
    std::wstring name;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint64_t dedicatedVramBytes = 0;
    GpuVendor vendor = GpuVendor::Unknown;
};

struct MonitorInfo {
    uint32_t adapterIndex = 0;
    uint32_t outputIndex = 0;
    std::wstring name;
    uint32_t width = 0;
    uint32_t height = 0;
    RECT desktopRect{0, 0, 0, 0};
    bool isPrimary = false;
};

// Owns the single shared ID3D11Device used by capture, hardware color conversion,
// and NVENC/AMF hardware encoding so textures stay in VRAM.
class D3DContext {
public:
    bool Initialize(uint32_t adapterIndex = 0);
    void Reset() noexcept;
    bool SetGpuThreadPriority(int priority) noexcept;
    static int FindDisplayAdapterIndex(uint32_t outputIndex = 0);
    static int FindVendorAdapterIndex(GpuVendor vendor);
    static std::vector<AdapterInfo> ListHardwareAdapters();
    static std::vector<MonitorInfo> ListDisplayMonitors();

    ID3D11Device* Device() const noexcept { return device_.Get(); }
    ID3D11DeviceContext* ImmediateContext() const noexcept { return context_.Get(); }
    ID3D11VideoDevice* VideoDevice() const noexcept { return videoDevice_.Get(); }
    ID3D11VideoContext* VideoContext() const noexcept { return videoContext_.Get(); }
    IDXGIAdapter1* Adapter() const noexcept { return adapter_.Get(); }
    IDXGIDevice* DxgiDevice() const noexcept { return dxgiDevice_.Get(); }

    const winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice&
    WinRTDevice() const noexcept {
        return winrtDevice_;
    }

    const AdapterInfo& Info() const noexcept { return info_; }

private:
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> videoDevice_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> videoContext_;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice_;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice winrtDevice_{nullptr};
    AdapterInfo info_{};
};

}  // namespace fr

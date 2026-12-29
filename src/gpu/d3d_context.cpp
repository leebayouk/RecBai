#include "gpu/d3d_context.h"
#include "util/logger.h"

#include <d3d11_4.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/base.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <vector>

namespace fr {
namespace {

GpuVendor ClassifyVendor(uint32_t vendorId) noexcept {
    switch (vendorId) {
        case 0x10DE:
            return GpuVendor::Nvidia;
        case 0x1002:
            return GpuVendor::Amd;
        case 0x8086:
            return GpuVendor::Intel;
        default:
            return GpuVendor::Unknown;
    }
}

template <typename Fn>
void ForEachAdapter(Fn&& fn) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return;
    }
    for (UINT i = 0; ; ++i) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (adapter && !fn(i, adapter.Get())) {
            break;
        }
    }
}

}  // namespace

bool D3DContext::SetGpuThreadPriority(int priority) noexcept {
    if (!dxgiDevice_) return false;
    const int requested = std::clamp(priority, -7, 7);
    if (SUCCEEDED(dxgiDevice_->SetGPUThreadPriority(requested))) {
        LogLine("INFO", "D3DContext: GPU thread priority set to %+d.", requested);
        return true;
    }
    // Without elevated privileges Windows may cap high positive priorities; step down cleanly.
    for (int fallback : {2, 1}) {
        if (fallback < requested && SUCCEEDED(dxgiDevice_->SetGPUThreadPriority(fallback))) {
            LogLine("INFO", "D3DContext: GPU thread priority %+d fell back to %+d.", requested, fallback);
            return true;
        }
    }
    return false;
}

void D3DContext::Reset() noexcept {
    winrtDevice_ = nullptr;
    dxgiDevice_.Reset();
    videoContext_.Reset();
    videoDevice_.Reset();
    context_.Reset();
    device_.Reset();
    adapter_.Reset();
    info_ = {};
}

bool D3DContext::Initialize(uint32_t adapterIndex) {
    Reset();
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        LogLine("ERROR", "D3DContext: CreateDXGIFactory1 failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    hr = factory->EnumAdapters1(adapterIndex, &adapter_);
    if (FAILED(hr)) {
        LogLine("ERROR", "D3DContext: EnumAdapters1(%u) failed (0x%08X).", adapterIndex, static_cast<unsigned>(hr));
        return false;
    }

    DXGI_ADAPTER_DESC1 desc{};
    adapter_->GetDesc1(&desc);
    info_.adapterIndex = adapterIndex;
    info_.name = desc.Description;
    info_.vendorId = desc.VendorId;
    info_.deviceId = desc.DeviceId;
    info_.dedicatedVramBytes = desc.DedicatedVideoMemory;
    info_.vendor = ClassifyVendor(desc.VendorId);

    constexpr D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    D3D_FEATURE_LEVEL achieved = D3D_FEATURE_LEVEL_11_0;
    hr = D3D11CreateDevice(adapter_.Get(),
                           D3D_DRIVER_TYPE_UNKNOWN,
                           nullptr,
                           flags,
                           levels,
                           static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                           D3D11_SDK_VERSION,
                           &device_,
                           &achieved,
                           &context_);
    if (FAILED(hr)) {
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = D3D11CreateDevice(adapter_.Get(),
                               D3D_DRIVER_TYPE_UNKNOWN,
                               nullptr,
                               flags,
                               levels,
                               static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
                               D3D11_SDK_VERSION,
                               &device_,
                               &achieved,
                               &context_);
    }
    if (FAILED(hr)) {
        LogLine("ERROR", "D3DContext: D3D11CreateDevice failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Multithread> multithread;
    if (SUCCEEDED(device_.As(&multithread))) {
        multithread->SetMultithreadProtected(TRUE);
    }

    hr = device_.As(&videoDevice_);
    if (FAILED(hr)) {
        LogLine("ERROR", "D3DContext: QueryInterface(ID3D11VideoDevice) failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    hr = context_.As(&videoContext_);
    if (FAILED(hr)) {
        LogLine("ERROR", "D3DContext: QueryInterface(ID3D11VideoContext) failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    hr = device_.As(&dxgiDevice_);
    if (FAILED(hr)) {
        LogLine("ERROR", "D3DContext: QueryInterface(IDXGIDevice) failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }

    winrt::com_ptr<IInspectable> inspectable;
    hr = CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice_.Get(), inspectable.put());
    if (FAILED(hr)) {
        LogLine("ERROR", "D3DContext: CreateDirect3D11DeviceFromDXGIDevice failed (0x%08X).", static_cast<unsigned>(hr));
        return false;
    }
    winrtDevice_ = inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
    return true;
}

int D3DContext::FindDisplayAdapterIndex(uint32_t outputIndex) {
    int found = -1;
    ForEachAdapter([&](UINT i, IDXGIAdapter1* adapter) {
        Microsoft::WRL::ComPtr<IDXGIOutput> output;
        if (SUCCEEDED(adapter->EnumOutputs(outputIndex, &output)) && output) {
            found = static_cast<int>(i);
            return false;
        }
        return true;
    });
    return found;
}

int D3DContext::FindVendorAdapterIndex(GpuVendor vendor) {
    int found = -1;
    ForEachAdapter([&](UINT i, IDXGIAdapter1* adapter) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) &&
            (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
            ClassifyVendor(desc.VendorId) == vendor) {
            found = static_cast<int>(i);
            return false;
        }
        return true;
    });
    return found;
}

std::vector<AdapterInfo> D3DContext::ListHardwareAdapters() {
    std::vector<AdapterInfo> list;
    ForEachAdapter([&](UINT i, IDXGIAdapter1* adapter) {
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) return true;
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) return true;
        if (desc.VendorId == 0x1414) return true;  // Skip Microsoft Basic Render Driver

        AdapterInfo info{};
        info.adapterIndex = i;
        info.name = desc.Description;
        info.vendorId = desc.VendorId;
        info.deviceId = desc.DeviceId;
        info.dedicatedVramBytes = desc.DedicatedVideoMemory;
        info.vendor = ClassifyVendor(desc.VendorId);
        list.push_back(std::move(info));
        return true;
    });
    return list;
}

std::vector<MonitorInfo> D3DContext::ListDisplayMonitors() {
    std::vector<MonitorInfo> list;
    uint32_t displayNum = 1;
    ForEachAdapter([&](UINT a, IDXGIAdapter1* adapter) {
        for (UINT o = 0; ; ++o) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (!output) continue;
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) {
                continue;
            }
            const uint32_t w = static_cast<uint32_t>(std::max<LONG>(0, desc.DesktopCoordinates.right - desc.DesktopCoordinates.left));
            const uint32_t h = static_cast<uint32_t>(std::max<LONG>(0, desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top));
            const bool primary = (desc.DesktopCoordinates.left == 0 && desc.DesktopCoordinates.top == 0);

            wchar_t label[128]{};
            if (primary) {
                std::swprintf(label, 128, L"Display %u (%ux%u \u2022 Primary)", displayNum, w, h);
            } else {
                std::swprintf(label, 128, L"Display %u (%ux%u)", displayNum, w, h);
            }

            MonitorInfo info{};
            info.adapterIndex = a;
            info.outputIndex = o;
            info.name = label;
            info.width = w;
            info.height = h;
            info.desktopRect = desc.DesktopCoordinates;
            info.isPrimary = primary;
            list.push_back(std::move(info));
            ++displayNum;
        }
        return true;
    });
    return list;
}

}  // namespace fr

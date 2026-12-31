#include "mux/quick_trim.h"
#include "util/clock.h"
#include "util/logger.h"

#ifdef _WIN32
#include <Windows.h>
#include <audioclient.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>
#endif

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#ifdef FR_ENABLE_FFMPEG
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244)
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixfmt.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif

namespace fr {
namespace {

#ifdef FR_ENABLE_FFMPEG
#ifdef _WIN32
std::wstring Utf8ToWidePath(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

void RemoveUtf8File(const std::string& utf8Path) noexcept {
    const std::wstring w = Utf8ToWidePath(utf8Path);
    if (!w.empty()) {
        DeleteFileW(w.c_str());
    }
}

uint64_t GetUtf8FileSize(const std::string& utf8Path) noexcept {
    const std::wstring w = Utf8ToWidePath(utf8Path);
    if (w.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(w.c_str(), GetFileExInfoStandard, &fad)) {
        return 0;
    }
    return (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
}
#else
void RemoveUtf8File(const std::string& path) noexcept {
    std::remove(path.c_str());
}

uint64_t GetUtf8FileSize(const std::string& path) noexcept {
    std::ifstream szCheck(path, std::ios::binary | std::ios::ate);
    if (szCheck.is_open()) {
        const auto pos = szCheck.tellg();
        if (pos > 0) return static_cast<uint64_t>(pos);
    }
    return 0;
}
#endif

bool EndsWithInsensitive(const std::string& s, const char* suffix) {
    const size_t suffixLen = std::strlen(suffix);
    if (s.size() < suffixLen) return false;
    const size_t offset = s.size() - suffixLen;
    for (size_t i = 0; i < suffixLen; ++i) {
        char a = s[offset + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

std::string FfmpegErr(int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(err, buf, sizeof(buf));
    return std::string(buf);
}

inline uint8_t ClampByte(int v) noexcept {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// Fast BT.709 YUV -> top-down BGRA converter with aspect-preserving downscale (zero swscale dependency).
bool ConvertFrameToBgraScaled(const AVFrame* f,
                              int maxW,
                              int maxH,
                              std::vector<uint8_t>& outBgra,
                              int& outW,
                              int& outH) {
    if (!f || f->width <= 0 || f->height <= 0 || maxW <= 0 || maxH <= 0) {
        return false;
    }

    const int fmt = f->format;
    const bool isYuv420p = (fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUVJ420P);
    const bool isNv12 = (fmt == AV_PIX_FMT_NV12);
    const bool isYuv420p10 = (fmt == AV_PIX_FMT_YUV420P10LE);
    const bool isP010 = (fmt == AV_PIX_FMT_P010LE);
    const bool isBgra = (fmt == AV_PIX_FMT_BGRA);
    if (!isYuv420p && !isNv12 && !isYuv420p10 && !isP010 && !isBgra) {
        return false;
    }

    const double scaleW = static_cast<double>(maxW) / static_cast<double>(f->width);
    const double scaleH = static_cast<double>(maxH) / static_cast<double>(f->height);
    const double scale = std::min(1.0, std::min(scaleW, scaleH));
    outW = std::max(2, static_cast<int>(std::lround(static_cast<double>(f->width) * scale)));
    outH = std::max(2, static_cast<int>(std::lround(static_cast<double>(f->height) * scale)));

    outBgra.resize(static_cast<size_t>(outW) * static_cast<size_t>(outH) * 4u);
    const bool fullRange = (fmt == AV_PIX_FMT_YUVJ420P || f->color_range == AVCOL_RANGE_JPEG);

    for (int dy = 0; dy < outH; ++dy) {
        const int sy = std::min(f->height - 1, (dy * f->height) / outH);
        const int cy = sy >> 1;
        uint8_t* dstRow = outBgra.data() + static_cast<size_t>(dy) * static_cast<size_t>(outW) * 4u;

        if (isBgra) {
            const uint8_t* srcRow = f->data[0] + static_cast<ptrdiff_t>(sy) * static_cast<ptrdiff_t>(f->linesize[0]);
            for (int dx = 0; dx < outW; ++dx) {
                const int sx = std::min(f->width - 1, (dx * f->width) / outW);
                std::memcpy(dstRow + dx * 4, srcRow + sx * 4, 4);
                dstRow[dx * 4 + 3] = 255;
            }
            continue;
        }

        const uint8_t* yRow = f->data[0] + static_cast<ptrdiff_t>(sy) * static_cast<ptrdiff_t>(f->linesize[0]);
        const uint8_t* uRow = f->data[1] + static_cast<ptrdiff_t>(cy) * static_cast<ptrdiff_t>(f->linesize[1]);
        const uint8_t* vRow = (isYuv420p || isYuv420p10)
                                  ? (f->data[2] + static_cast<ptrdiff_t>(cy) * static_cast<ptrdiff_t>(f->linesize[2]))
                                  : nullptr;

        for (int dx = 0; dx < outW; ++dx) {
            const int sx = std::min(f->width - 1, (dx * f->width) / outW);
            const int cx = sx >> 1;

            int yVal = 0;
            int uVal = 128;
            int vVal = 128;

            if (isYuv420p) {
                yVal = yRow[sx];
                uVal = uRow[cx];
                vVal = vRow[cx];
            } else if (isNv12) {
                yVal = yRow[sx];
                uVal = uRow[cx * 2];
                vVal = uRow[cx * 2 + 1];
            } else if (isYuv420p10) {
                yVal = reinterpret_cast<const uint16_t*>(yRow)[sx] >> 2;
                uVal = reinterpret_cast<const uint16_t*>(uRow)[cx] >> 2;
                vVal = reinterpret_cast<const uint16_t*>(vRow)[cx] >> 2;
            } else {  // P010LE
                yVal = reinterpret_cast<const uint16_t*>(yRow)[sx] >> 8;
                uVal = reinterpret_cast<const uint16_t*>(uRow)[cx * 2] >> 8;
                vVal = reinterpret_cast<const uint16_t*>(uRow)[cx * 2 + 1] >> 8;
            }

            const int d = uVal - 128;
            const int e = vVal - 128;
            int r = 0, g = 0, b = 0;
            if (fullRange) {
                const int c = yVal * 256;
                r = (c + 403 * e + 128) >> 8;
                g = (c - 48 * d - 120 * e + 128) >> 8;
                b = (c + 475 * d + 128) >> 8;
            } else {
                // BT.709 studio swing (16..235)
                const int c = std::max(0, yVal - 16) * 298;
                r = (c + 459 * e + 128) >> 8;
                g = (c - 55 * d - 136 * e + 128) >> 8;
                b = (c + 541 * d + 128) >> 8;
            }

            dstRow[dx * 4 + 0] = ClampByte(b);
            dstRow[dx * 4 + 1] = ClampByte(g);
            dstRow[dx * 4 + 2] = ClampByte(r);
            dstRow[dx * 4 + 3] = 255;
        }
    }
    return true;
}

#ifdef _WIN32
// Lightweight D3D11 GPU YUV420P / NV12 -> scaled BGRA preview converter with automatic CPU fallback.
struct GpuPreviewScaler {
    Microsoft::WRL::ComPtr<ID3D11Device> dev;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psYuv420;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> psNv12;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> samp;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> texY, texU, texV, texUV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srvY, srvU, srvV, srvUV;
    int srcW = 0, srcH = 0;
    bool srcIsNv12 = false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> rtTex, stageTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    int dstW = 0, dstH = 0;

    bool initAttempted = false;
    bool ready = false;

    struct alignas(16) YuvCb {
        float fullRange;
        float pad[3];
    };

    bool EnsureInit() {
        if (initAttempted) return ready;
        initAttempted = true;

        constexpr D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_0};
        D3D_FEATURE_LEVEL outFl = D3D_FEATURE_LEVEL_11_0;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                     D3D11_CREATE_DEVICE_SINGLETHREADED,
                                     fls, 1, D3D11_SDK_VERSION, &dev, &outFl, &ctx)) || !dev || !ctx) {
            return false;
        }

        static constexpr char kHlsl[] = R"(
cbuffer YuvCB : register(b0) { float fullRange; float3 pad; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id & 1u) ? 1.0 : 0.0, (id & 2u) ? 1.0 : 0.0);
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}
Texture2D texY : register(t0);
Texture2D texU : register(t1);
Texture2D texV : register(t2);
SamplerState linSamp : register(s0);
float4 YuvToRgba(float y, float u, float v) {
    float d = u - 0.50196078;
    float e = v - 0.50196078;
    float3 rgb;
    if (fullRange > 0.5) {
        rgb = float3(y + 1.5748 * e, y - 0.1873 * d - 0.4681 * e, y + 1.8556 * d);
    } else {
        float c = max(0.0, (y - 0.0627451) * 1.16438356);
        rgb = float3(c + 1.79274 * e, c - 0.21325 * d - 0.53291 * e, c + 2.11240 * d);
    }
    return float4(saturate(rgb), 1.0);
}
float4 PSYuv420(VSOut i) : SV_Target {
    return YuvToRgba(texY.SampleLevel(linSamp, i.uv, 0).r,
                     texU.SampleLevel(linSamp, i.uv, 0).r,
                     texV.SampleLevel(linSamp, i.uv, 0).r);
}
float4 PSNv12(VSOut i) : SV_Target {
    float2 uv = texU.SampleLevel(linSamp, i.uv, 0).rg;
    return YuvToRgba(texY.SampleLevel(linSamp, i.uv, 0).r, uv.x, uv.y);
}
)";
        Microsoft::WRL::ComPtr<ID3DBlob> vsB, ps420B, psNv12B;
        if (FAILED(D3DCompile(kHlsl, std::strlen(kHlsl), nullptr, nullptr, nullptr, "VSMain", "vs_4_0", 0, 0, &vsB, nullptr)) ||
            FAILED(D3DCompile(kHlsl, std::strlen(kHlsl), nullptr, nullptr, nullptr, "PSYuv420", "ps_4_0", 0, 0, &ps420B, nullptr)) ||
            FAILED(D3DCompile(kHlsl, std::strlen(kHlsl), nullptr, nullptr, nullptr, "PSNv12", "ps_4_0", 0, 0, &psNv12B, nullptr))) {
            return false;
        }
        if (FAILED(dev->CreateVertexShader(vsB->GetBufferPointer(), vsB->GetBufferSize(), nullptr, &vs)) ||
            FAILED(dev->CreatePixelShader(ps420B->GetBufferPointer(), ps420B->GetBufferSize(), nullptr, &psYuv420)) ||
            FAILED(dev->CreatePixelShader(psNv12B->GetBufferPointer(), psNv12B->GetBufferSize(), nullptr, &psNv12))) {
            return false;
        }

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(dev->CreateSamplerState(&sd, &samp))) return false;

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(YuvCb);
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(dev->CreateBuffer(&cbd, nullptr, &cb))) return false;

        ready = true;
        return true;
    }

    bool Convert(const AVFrame* f, int maxW, int maxH, std::vector<uint8_t>& outBgra, int& outW, int& outH) {
        if (!f || f->width < 2 || f->height < 2 || maxW <= 0 || maxH <= 0) return false;
        const int fmt = f->format;
        const bool isYuv420 = (fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUVJ420P);
        const bool isNv12 = (fmt == AV_PIX_FMT_NV12);
        if (!isYuv420 && !isNv12) return false;
        if (f->linesize[0] < f->width || f->linesize[1] <= 0 || (isYuv420 && f->linesize[2] <= 0)) return false;
        if (!EnsureInit()) return false;

        const double scale = std::min(1.0, std::min(static_cast<double>(maxW) / f->width, static_cast<double>(maxH) / f->height));
        const int tw = std::max(2, static_cast<int>(std::lround(f->width * scale)));
        const int th = std::max(2, static_cast<int>(std::lround(f->height * scale)));
        const int cw = std::max(1, (f->width + 1) / 2);
        const int ch = std::max(1, (f->height + 1) / 2);

        if (srcW != f->width || srcH != f->height || srcIsNv12 != isNv12) {
            texY.Reset(); srvY.Reset(); texU.Reset(); srvU.Reset();
            texV.Reset(); srvV.Reset(); texUV.Reset(); srvUV.Reset();
            auto mkDynTex = [&](int w, int h, DXGI_FORMAT df,
                                Microsoft::WRL::ComPtr<ID3D11Texture2D>& t,
                                Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& s) -> bool {
                D3D11_TEXTURE2D_DESC td{};
                td.Width = static_cast<UINT>(w);
                td.Height = static_cast<UINT>(h);
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = df;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_DYNAMIC;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                return SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &t)) &&
                       SUCCEEDED(dev->CreateShaderResourceView(t.Get(), nullptr, &s));
            };
            if (!mkDynTex(f->width, f->height, DXGI_FORMAT_R8_UNORM, texY, srvY)) return false;
            if (isNv12) {
                if (!mkDynTex(cw, ch, DXGI_FORMAT_R8G8_UNORM, texUV, srvUV)) return false;
            } else {
                if (!mkDynTex(cw, ch, DXGI_FORMAT_R8_UNORM, texU, srvU) ||
                    !mkDynTex(cw, ch, DXGI_FORMAT_R8_UNORM, texV, srvV)) return false;
            }
            srcW = f->width; srcH = f->height; srcIsNv12 = isNv12;
        }

        if (dstW != tw || dstH != th || !rtTex || !stageTex || !rtv) {
            rtTex.Reset(); stageTex.Reset(); rtv.Reset();
            D3D11_TEXTURE2D_DESC rd{};
            rd.Width = static_cast<UINT>(tw);
            rd.Height = static_cast<UINT>(th);
            rd.MipLevels = 1; rd.ArraySize = 1;
            rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            rd.SampleDesc.Count = 1;
            rd.Usage = D3D11_USAGE_DEFAULT;
            rd.BindFlags = D3D11_BIND_RENDER_TARGET;
            if (FAILED(dev->CreateTexture2D(&rd, nullptr, &rtTex)) ||
                FAILED(dev->CreateRenderTargetView(rtTex.Get(), nullptr, &rtv))) return false;
            rd.Usage = D3D11_USAGE_STAGING;
            rd.BindFlags = 0;
            rd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(dev->CreateTexture2D(&rd, nullptr, &stageTex))) return false;
            dstW = tw; dstH = th;
        }

        auto uploadPlane = [&](ID3D11Texture2D* tex, const uint8_t* src, int srcPitch, int rowBytes, int rows) -> bool {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (FAILED(ctx->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
            auto* dst = static_cast<uint8_t*>(m.pData);
            for (int y = 0; y < rows; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * m.RowPitch,
                            src + static_cast<ptrdiff_t>(y) * srcPitch,
                            static_cast<size_t>(rowBytes));
            }
            ctx->Unmap(tex, 0);
            return true;
        };

        if (!uploadPlane(texY.Get(), f->data[0], f->linesize[0], f->width, f->height)) return false;
        if (isNv12) {
            if (!uploadPlane(texUV.Get(), f->data[1], f->linesize[1], cw * 2, ch)) return false;
        } else {
            if (!uploadPlane(texU.Get(), f->data[1], f->linesize[1], cw, ch) ||
                !uploadPlane(texV.Get(), f->data[2], f->linesize[2], cw, ch)) return false;
        }

        YuvCb cbData{};
        cbData.fullRange = (fmt == AV_PIX_FMT_YUVJ420P || f->color_range == AVCOL_RANGE_JPEG) ? 1.0f : 0.0f;
        ctx->UpdateSubresource(cb.Get(), 0, nullptr, &cbData, 0, 0);

        ID3D11RenderTargetView* rtvPtr = rtv.Get();
        ctx->OMSetRenderTargets(1, &rtvPtr, nullptr);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->RSSetState(nullptr);
        D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(tw), static_cast<float>(th), 0.0f, 1.0f};
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(isNv12 ? psNv12.Get() : psYuv420.Get(), nullptr, 0);
        ID3D11Buffer* cbPtr = cb.Get();
        ID3D11SamplerState* smpPtr = samp.Get();
        ID3D11ShaderResourceView* srvs[3] = {
            srvY.Get(), isNv12 ? srvUV.Get() : srvU.Get(), isNv12 ? nullptr : srvV.Get()
        };
        ctx->PSSetConstantBuffers(0, 1, &cbPtr);
        ctx->PSSetSamplers(0, 1, &smpPtr);
        ctx->PSSetShaderResources(0, 3, srvs);
        ctx->Draw(4, 0);

        ID3D11ShaderResourceView* nullSrvs[3] = {nullptr, nullptr, nullptr};
        ID3D11RenderTargetView* nullRtv = nullptr;
        ctx->PSSetShaderResources(0, 3, nullSrvs);
        ctx->OMSetRenderTargets(1, &nullRtv, nullptr);

        ctx->CopyResource(stageTex.Get(), rtTex.Get());
        D3D11_MAPPED_SUBRESOURCE rm{};
        if (FAILED(ctx->Map(stageTex.Get(), 0, D3D11_MAP_READ, 0, &rm))) return false;
        outW = tw; outH = th;
        outBgra.resize(static_cast<size_t>(tw) * static_cast<size_t>(th) * 4u);
        const auto* srcP = static_cast<const uint8_t*>(rm.pData);
        const size_t rowB = static_cast<size_t>(tw) * 4u;
        for (int y = 0; y < th; ++y) {
            std::memcpy(outBgra.data() + static_cast<size_t>(y) * rowB,
                        srcP + static_cast<size_t>(y) * rm.RowPitch, rowB);
        }
        ctx->Unmap(stageTex.Get(), 0);
        return true;
    }
};
#endif

bool ConvertPreviewFrame(const AVFrame* f,
                         bool useGpuScaler,
                         void*& gpuScalerSlot,
                         int maxW,
                         int maxH,
                         std::vector<uint8_t>& outBgra,
                         int& outW,
                         int& outH) {
#ifdef _WIN32
    if (useGpuScaler) {
        if (!gpuScalerSlot) gpuScalerSlot = new GpuPreviewScaler();
        if (static_cast<GpuPreviewScaler*>(gpuScalerSlot)->Convert(f, maxW, maxH, outBgra, outW, outH)) {
            return true;
        }
    }
#else
    (void)useGpuScaler;
    (void)gpuScalerSlot;
#endif
    return ConvertFrameToBgraScaled(f, maxW, maxH, outBgra, outW, outH);
}

#endif

}  // namespace

bool ProbeVideoDurationSec(const std::string& inputPath, double& outDurationSec) {
    outDurationSec = 0.0;
#ifdef FR_ENABLE_FFMPEG
    AVFormatContext* inCtx = nullptr;
    if (avformat_open_input(&inCtx, inputPath.c_str(), nullptr, nullptr) < 0 || !inCtx) {
        return false;
    }
    bool ok = false;
    if (avformat_find_stream_info(inCtx, nullptr) >= 0) {
        if (inCtx->duration != AV_NOPTS_VALUE && inCtx->duration > 0) {
            outDurationSec = static_cast<double>(inCtx->duration) / static_cast<double>(AV_TIME_BASE);
            ok = true;
        } else {
            for (unsigned i = 0; i < inCtx->nb_streams; ++i) {
                const AVStream* st = inCtx->streams[i];
                if (st && st->duration != AV_NOPTS_VALUE && st->duration > 0) {
                    const double d = static_cast<double>(st->duration) * av_q2d(st->time_base);
                    if (d > outDurationSec) {
                        outDurationSec = d;
                        ok = true;
                    }
                }
            }
        }
    }
    avformat_close_input(&inCtx);
    return ok && outDurationSec > 0.05;
#else
    (void)inputPath;
    return false;
#endif
}

bool LosslessTrimVideo(const std::string& inputPath,
                       const std::string& outputPath,
                       double startSec,
                       double endSec,
                       std::string& outError,
                       uint64_t& outBytes) {
    outBytes = 0;
#ifdef FR_ENABLE_FFMPEG
    if (inputPath.empty() || outputPath.empty() || inputPath == outputPath) {
        outError = "Invalid input or output path.";
        return false;
    }
    startSec = std::max(0.0, startSec);
    if (endSec <= startSec + 0.05) {
        outError = "End time must be after start time.";
        return false;
    }

    AVFormatContext* inCtx = nullptr;
    int ret = avformat_open_input(&inCtx, inputPath.c_str(), nullptr, nullptr);
    if (ret < 0 || !inCtx) {
        outError = "Could not open input video (" + FfmpegErr(ret) + ").";
        return false;
    }

    AVFormatContext* outCtx = nullptr;
    AVPacket* pkt = nullptr;
    auto cleanup = [&]() {
        if (pkt) av_packet_free(&pkt);
        if (outCtx) {
            if (!(outCtx->oformat->flags & AVFMT_NOFILE) && outCtx->pb) {
                avio_closep(&outCtx->pb);
            }
            avformat_free_context(outCtx);
            outCtx = nullptr;
        }
        if (inCtx) {
            avformat_close_input(&inCtx);
        }
    };

    ret = avformat_find_stream_info(inCtx, nullptr);
    if (ret < 0) {
        outError = "Failed to inspect video streams (" + FfmpegErr(ret) + ").";
        cleanup();
        return false;
    }

    ret = avformat_alloc_output_context2(&outCtx, nullptr, nullptr, outputPath.c_str());
    if (ret < 0 || !outCtx) {
        outError = "Failed to initialize output container (" + FfmpegErr(ret) + ").";
        cleanup();
        return false;
    }

    const bool isMp4 = EndsWithInsensitive(outputPath, ".mp4");
    std::vector<int> streamMap(inCtx->nb_streams, -1);
    int videoStreamIdx = -1;
    int outIdx = 0;

    for (unsigned i = 0; i < inCtx->nb_streams; ++i) {
        const AVStream* inSt = inCtx->streams[i];
        if (!inSt || !inSt->codecpar) continue;
        const AVMediaType type = inSt->codecpar->codec_type;
        if (type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_AUDIO) {
            continue;
        }
        AVStream* outSt = avformat_new_stream(outCtx, nullptr);
        if (!outSt) {
            outError = "Failed to allocate output stream.";
            cleanup();
            return false;
        }
        if (avcodec_parameters_copy(outSt->codecpar, inSt->codecpar) < 0) {
            outError = "Failed to copy stream parameters.";
            cleanup();
            return false;
        }
        if (type == AVMEDIA_TYPE_VIDEO && inSt->codecpar->codec_id == AV_CODEC_ID_HEVC && isMp4) {
            outSt->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
        } else {
            outSt->codecpar->codec_tag = 0;
        }
        outSt->time_base = inSt->time_base;
        outSt->avg_frame_rate = inSt->avg_frame_rate;
        outSt->r_frame_rate = inSt->r_frame_rate;
        streamMap[i] = outIdx++;
        if (type == AVMEDIA_TYPE_VIDEO && videoStreamIdx < 0) {
            videoStreamIdx = static_cast<int>(i);
        }
    }

    if (outIdx == 0) {
        outError = "No video or audio streams found.";
        cleanup();
        return false;
    }

    if (!(outCtx->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&outCtx->pb, outputPath.c_str(), AVIO_FLAG_WRITE);
        if (ret < 0) {
            outError = "Could not create trimmed file (" + FfmpegErr(ret) + ").";
            cleanup();
            return false;
        }
    }

    AVDictionary* opts = nullptr;
    if (isMp4) {
        av_dict_set(&opts, "movflags", "+faststart", 0);
    }
    ret = avformat_write_header(outCtx, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        outError = "Failed to write output header (" + FfmpegErr(ret) + ").";
        cleanup();
        RemoveUtf8File(outputPath);
        return false;
    }

    if (startSec > 0.0) {
        const int64_t seekUs = static_cast<int64_t>(startSec * static_cast<double>(AV_TIME_BASE));
        av_seek_frame(inCtx, -1, seekUs, AVSEEK_FLAG_BACKWARD);
    }

    pkt = av_packet_alloc();
    if (!pkt) {
        outError = "Out of memory allocating packet.";
        cleanup();
        RemoveUtf8File(outputPath);
        return false;
    }

    std::vector<int64_t> lastDts(static_cast<size_t>(outIdx), INT64_MIN);
    std::vector<int64_t> baseInTbCache(inCtx->nb_streams, 0);
    bool gotVideoStart = (videoStreamIdx < 0);
    double baseSec = startSec;
    auto refreshBaseCache = [&]() {
        const int64_t baseUs = static_cast<int64_t>(baseSec * 1'000'000.0);
        for (unsigned s = 0; s < inCtx->nb_streams; ++s) {
            if (streamMap[s] >= 0 && inCtx->streams[s]) {
                baseInTbCache[s] = av_rescale_q(baseUs, AVRational{1, 1'000'000}, inCtx->streams[s]->time_base);
            }
        }
    };
    if (gotVideoStart) refreshBaseCache();
    uint64_t writtenPackets = 0;
    bool writeFailed = false;

    while (av_read_frame(inCtx, pkt) >= 0) {
        const int inIdx = pkt->stream_index;
        if (inIdx < 0 || static_cast<unsigned>(inIdx) >= inCtx->nb_streams || streamMap[inIdx] < 0) {
            av_packet_unref(pkt);
            continue;
        }
        const int mappedOut = streamMap[inIdx];
        const AVStream* inSt = inCtx->streams[inIdx];
        AVStream* outSt = outCtx->streams[mappedOut];
        const double tb = av_q2d(inSt->time_base);

        const int64_t rawTs = (pkt->pts != AV_NOPTS_VALUE) ? pkt->pts : pkt->dts;
        const double pktSec = (rawTs != AV_NOPTS_VALUE) ? (static_cast<double>(rawTs) * tb) : 0.0;
        const double dtsSec = (pkt->dts != AV_NOPTS_VALUE) ? (static_cast<double>(pkt->dts) * tb) : pktSec;

        if (!gotVideoStart) {
            if (inIdx != videoStreamIdx) {
                av_packet_unref(pkt);
                continue;
            }
            if ((pkt->flags & AV_PKT_FLAG_KEY) == 0) {
                av_packet_unref(pkt);
                continue;
            }
            gotVideoStart = true;
            baseSec = pktSec;
            refreshBaseCache();
        } else {
            bool breakLoop = false;
            if (!ShouldKeepTrimPacket(pktSec, dtsSec, baseSec, endSec,
                                      inIdx == videoStreamIdx, videoStreamIdx >= 0, breakLoop)) {
                av_packet_unref(pkt);
                if (breakLoop) break;
                continue;
            }
        }

        const int64_t baseInTb = baseInTbCache[static_cast<size_t>(inIdx)];

        if (pkt->pts != AV_NOPTS_VALUE) {
            pkt->pts = std::max<int64_t>(0, pkt->pts - baseInTb);
        }
        if (pkt->dts != AV_NOPTS_VALUE) {
            pkt->dts = std::max<int64_t>(0, pkt->dts - baseInTb);
        }
        av_packet_rescale_ts(pkt, inSt->time_base, outSt->time_base);

        if (pkt->dts != AV_NOPTS_VALUE) {
            if (lastDts[mappedOut] != INT64_MIN && pkt->dts <= lastDts[mappedOut]) {
                pkt->dts = lastDts[mappedOut] + 1;
            }
            if (pkt->pts != AV_NOPTS_VALUE && pkt->pts < pkt->dts) {
                pkt->pts = pkt->dts;
            }
            lastDts[mappedOut] = pkt->dts;
        }

        pkt->stream_index = mappedOut;
        pkt->pos = -1;
        const int writeRet = av_interleaved_write_frame(outCtx, pkt);
        av_packet_unref(pkt);
        if (writeRet < 0) {
            outError = "Failed to write trimmed media (" + FfmpegErr(writeRet) + ").";
            writeFailed = true;
            break;
        }
        ++writtenPackets;
    }

    if (!writeFailed && writtenPackets > 0) {
        const int trRet = av_write_trailer(outCtx);
        if (trRet < 0) {
            outError = "Failed to finalize trimmed video (" + FfmpegErr(trRet) + ").";
            writeFailed = true;
        }
    }
    cleanup();

    if (writeFailed) {
        RemoveUtf8File(outputPath);
        return false;
    }

    if (writtenPackets == 0) {
        RemoveUtf8File(outputPath);
        outError = "No keyframes found inside the selected trim range.";
        return false;
    }

    outBytes = GetUtf8FileSize(outputPath);
    if (outBytes == 0) {
        RemoveUtf8File(outputPath);
        outError = "Trimmed output file is empty.";
        return false;
    }

    LogLine("INFO", "QuickTrim: Trimmed [%.2fs..%.2fs] -> %s (%llu bytes, %llu pkts).",
            startSec, endSec, outputPath.c_str(),
            static_cast<unsigned long long>(outBytes),
            static_cast<unsigned long long>(writtenPackets));
    return true;
#else
    (void)inputPath;
    (void)outputPath;
    (void)startSec;
    (void)endSec;
    outError = "Quick-Trim requires an FFmpeg-enabled build.";
    return false;
#endif
}

VideoFramePreviewer::~VideoFramePreviewer() {
    Close();
}

void VideoFramePreviewer::Close() {
#ifdef FR_ENABLE_FFMPEG
    if (pkt_) {
        auto* p = static_cast<AVPacket*>(pkt_);
        av_packet_free(&p);
        pkt_ = nullptr;
    }
    if (frame_) {
        auto* f = static_cast<AVFrame*>(frame_);
        av_frame_free(&f);
        frame_ = nullptr;
    }
    if (decCtx_) {
        auto* c = static_cast<AVCodecContext*>(decCtx_);
        avcodec_free_context(&c);
        decCtx_ = nullptr;
    }
    if (fmtCtx_) {
        auto* fc = static_cast<AVFormatContext*>(fmtCtx_);
        avformat_close_input(&fc);
        fmtCtx_ = nullptr;
    }
#ifdef _WIN32
    if (gpuScaler_) {
        delete static_cast<GpuPreviewScaler*>(gpuScaler_);
        gpuScaler_ = nullptr;
    }
#endif
#endif
    videoStreamIdx_ = -1;
}

bool VideoFramePreviewer::Open(const std::string& inputPath, bool useGpuScaler) {
    Close();
    useGpuScaler_ = useGpuScaler;
#ifdef FR_ENABLE_FFMPEG
    if (inputPath.empty()) return false;

    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, inputPath.c_str(), nullptr, nullptr) < 0 || !fc) {
        return false;
    }
    fmtCtx_ = fc;

    if (avformat_find_stream_info(fc, nullptr) < 0) {
        Close();
        return false;
    }

    const AVCodec* decoder = nullptr;
    const int vIdx = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
    if (vIdx < 0 || !decoder) {
        Close();
        return false;
    }
    videoStreamIdx_ = vIdx;

    AVCodecContext* dc = avcodec_alloc_context3(decoder);
    if (!dc) {
        Close();
        return false;
    }
    decCtx_ = dc;

    if (avcodec_parameters_to_context(dc, fc->streams[vIdx]->codecpar) < 0) {
        Close();
        return false;
    }
    dc->thread_count = 4;
    if (avcodec_open2(dc, decoder, nullptr) < 0) {
        Close();
        return false;
    }

    frame_ = av_frame_alloc();
    pkt_ = av_packet_alloc();
    if (!frame_ || !pkt_) {
        Close();
        return false;
    }
    return true;
#else
    (void)inputPath;
    return false;
#endif
}

bool VideoFramePreviewer::DecodeFrameAt(double targetSec,
                                        int maxW,
                                        int maxH,
                                        std::vector<uint8_t>& outBgra,
                                        int& outW,
                                        int& outH) {
    double dummySec = 0.0;
    return SeekAndDecode(targetSec, maxW, maxH, outBgra, outW, outH, dummySec);
}

bool VideoFramePreviewer::SeekAndDecode(double targetSec,
                                        int maxW,
                                        int maxH,
                                        std::vector<uint8_t>& outBgra,
                                        int& outW,
                                        int& outH,
                                        double& outFrameSec) {
    outFrameSec = targetSec;
#ifdef FR_ENABLE_FFMPEG
    if (!fmtCtx_ || !decCtx_ || !frame_ || !pkt_ || videoStreamIdx_ < 0) {
        return false;
    }
    auto* fc = static_cast<AVFormatContext*>(fmtCtx_);
    auto* dc = static_cast<AVCodecContext*>(decCtx_);
    auto* f = static_cast<AVFrame*>(frame_);
    auto* p = static_cast<AVPacket*>(pkt_);
    const AVStream* st = fc->streams[videoStreamIdx_];

    targetSec = std::max(0.0, targetSec);
    const int64_t seekTs = av_rescale_q(
        static_cast<int64_t>(targetSec * 1'000'000.0),
        AVRational{1, 1'000'000},
        st->time_base);

    av_seek_frame(fc, videoStreamIdx_, seekTs, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(dc);

    bool gotAnyFrame = false;
    int decodedCount = 0;
    constexpr int kMaxDecodeSteps = 1000;
    AVFrame* lastGood = av_frame_alloc();
    auto freeLastGood = [&]() {
        if (lastGood) av_frame_free(&lastGood);
    };

    while (av_read_frame(fc, p) >= 0) {
        if (p->stream_index != videoStreamIdx_) {
            av_packet_unref(p);
            continue;
        }
        const int sendRet = avcodec_send_packet(dc, p);
        av_packet_unref(p);
        if (sendRet < 0) {
            continue;
        }

        while (avcodec_receive_frame(dc, f) == 0) {
            gotAnyFrame = true;
            ++decodedCount;
            const int64_t ts = (f->best_effort_timestamp != AV_NOPTS_VALUE) ? f->best_effort_timestamp : f->pts;
            const double frameSec = (ts != AV_NOPTS_VALUE) ? (static_cast<double>(ts) * av_q2d(st->time_base)) : targetSec;
            outFrameSec = frameSec;
            if (frameSec >= targetSec - 0.02 || decodedCount >= kMaxDecodeSteps) {
                const bool ok = ConvertPreviewFrame(f, useGpuScaler_, gpuScaler_, maxW, maxH, outBgra, outW, outH);
                freeLastGood();
                return ok;
            }
            if (lastGood) {
                av_frame_unref(lastGood);
                av_frame_move_ref(lastGood, f);
            }
        }
    }

    avcodec_send_packet(dc, nullptr);
    while (avcodec_receive_frame(dc, f) == 0) {
        gotAnyFrame = true;
        const int64_t ts = (f->best_effort_timestamp != AV_NOPTS_VALUE) ? f->best_effort_timestamp : f->pts;
        if (ts != AV_NOPTS_VALUE) outFrameSec = static_cast<double>(ts) * av_q2d(st->time_base);
        if (lastGood) {
            av_frame_unref(lastGood);
            av_frame_move_ref(lastGood, f);
        }
    }
    bool ok = false;
    if (gotAnyFrame && lastGood && lastGood->data[0]) {
        ok = ConvertPreviewFrame(lastGood, useGpuScaler_, gpuScaler_, maxW, maxH, outBgra, outW, outH);
    }
    freeLastGood();
    return ok;
#else
    (void)targetSec; (void)maxW; (void)maxH; (void)outBgra; (void)outW; (void)outH;
    return false;
#endif
}

bool VideoFramePreviewer::DecodeNextFrame(double minTargetSec,
                                          int maxW,
                                          int maxH,
                                          std::vector<uint8_t>& outBgra,
                                          int& outW,
                                          int& outH,
                                          double& outFrameSec) {
#ifdef FR_ENABLE_FFMPEG
    if (!fmtCtx_ || !decCtx_ || !frame_ || !pkt_ || videoStreamIdx_ < 0) {
        return false;
    }
    auto* fc = static_cast<AVFormatContext*>(fmtCtx_);
    auto* dc = static_cast<AVCodecContext*>(decCtx_);
    auto* f = static_cast<AVFrame*>(frame_);
    auto* p = static_cast<AVPacket*>(pkt_);
    const AVStream* st = fc->streams[videoStreamIdx_];
    const double tb = av_q2d(st->time_base);

    // First drain any buffered frame already inside the decoder
    while (avcodec_receive_frame(dc, f) == 0) {
        const int64_t ts = (f->best_effort_timestamp != AV_NOPTS_VALUE) ? f->best_effort_timestamp : f->pts;
        const double frameSec = (ts != AV_NOPTS_VALUE) ? (static_cast<double>(ts) * tb) : minTargetSec;
        outFrameSec = frameSec;
        if (frameSec >= minTargetSec - 0.008) {
            return ConvertPreviewFrame(f, useGpuScaler_, gpuScaler_, maxW, maxH, outBgra, outW, outH);
        }
    }

    int steps = 0;
    constexpr int kMaxSeqSteps = 240;
    while (av_read_frame(fc, p) >= 0) {
        if (p->stream_index != videoStreamIdx_) {
            av_packet_unref(p);
            continue;
        }
        const int sendRet = avcodec_send_packet(dc, p);
        av_packet_unref(p);
        if (sendRet < 0) {
            continue;
        }
        while (avcodec_receive_frame(dc, f) == 0) {
            ++steps;
            const int64_t ts = (f->best_effort_timestamp != AV_NOPTS_VALUE) ? f->best_effort_timestamp : f->pts;
            const double frameSec = (ts != AV_NOPTS_VALUE) ? (static_cast<double>(ts) * tb) : minTargetSec;
            outFrameSec = frameSec;
            if (frameSec >= minTargetSec - 0.008 || steps >= kMaxSeqSteps) {
                return ConvertPreviewFrame(f, useGpuScaler_, gpuScaler_, maxW, maxH, outBgra, outW, outH);
            }
        }
    }
    return false;
#else
    (void)minTargetSec; (void)maxW; (void)maxH; (void)outBgra; (void)outW; (void)outH; (void)outFrameSec;
    return false;
#endif
}


bool ExtractVideoThumbnailAndDuration(const std::string& inputPath,
                                      int maxW,
                                      int maxH,
                                      std::vector<uint8_t>& outBgra,
                                      int& outW,
                                      int& outH,
                                      double& outDurationSec) {
    outW = 0;
    outH = 0;
    outBgra.clear();
    outDurationSec = 0.0;
    if (!ProbeVideoDurationSec(inputPath, outDurationSec)) {
        return false;
    }
    VideoFramePreviewer previewer;
    if (!previewer.Open(inputPath, false)) {
        return false;
    }
    const double sampleSec = (outDurationSec > 2.0) ? std::min(1.5, outDurationSec * 0.12) : 0.0;
    bool ok = previewer.DecodeFrameAt(sampleSec, maxW, maxH, outBgra, outW, outH);
    if (!ok && sampleSec > 0.0) {
        ok = previewer.DecodeFrameAt(0.0, maxW, maxH, outBgra, outW, outH);
    }
    previewer.Close();
    return ok;
}

bool ExtractAudioWaveformPeaks(const std::string& inputPath,
                               int numBins,
                               std::vector<float>& outPeaks,
                               const std::atomic<bool>* cancelFlag) {
    outPeaks.clear();
    if (inputPath.empty() || numBins <= 0) return false;
#ifdef FR_ENABLE_FFMPEG
    double durSec = 0.0;
    if (!ProbeVideoDurationSec(inputPath, durSec) || durSec <= 0.05) {
        return false;
    }

    AVFormatContext* fc = nullptr;
    if (avformat_open_input(&fc, inputPath.c_str(), nullptr, nullptr) < 0 || !fc) {
        return false;
    }
    AVCodecContext* dc = nullptr;
    AVFrame* f = nullptr;
    AVPacket* p = nullptr;
    auto cleanup = [&]() {
        if (p) av_packet_free(&p);
        if (f) av_frame_free(&f);
        if (dc) avcodec_free_context(&dc);
        if (fc) avformat_close_input(&fc);
    };

    if (avformat_find_stream_info(fc, nullptr) < 0) {
        cleanup();
        return false;
    }
    const AVCodec* decoder = nullptr;
    const int aIdx = av_find_best_stream(fc, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
    if (aIdx < 0 || !decoder) {
        cleanup();
        return false;
    }

    dc = avcodec_alloc_context3(decoder);
    if (!dc || avcodec_parameters_to_context(dc, fc->streams[aIdx]->codecpar) < 0) {
        cleanup();
        return false;
    }
    dc->thread_count = 2;
    if (avcodec_open2(dc, decoder, nullptr) < 0) {
        cleanup();
        return false;
    }

    f = av_frame_alloc();
    p = av_packet_alloc();
    if (!f || !p) {
        cleanup();
        return false;
    }

    outPeaks.assign(static_cast<size_t>(numBins), 0.0f);
    const AVStream* st = fc->streams[aIdx];
    const double tb = av_q2d(st->time_base);
    auto measureFramePeak = [](const AVFrame* frame) noexcept -> float {
        float peak = 0.0f;
        const int nb = frame->nb_samples;
        const int ch = std::max(1, frame->ch_layout.nb_channels);
        const int step = std::max(1, nb / 32);

        if (frame->format == AV_SAMPLE_FMT_FLTP && frame->data[0]) {
            const auto* d0 = reinterpret_cast<const float*>(frame->data[0]);
            for (int i = 0; i < nb; i += step) peak = std::max(peak, std::fabs(d0[i]));
        } else if (frame->format == AV_SAMPLE_FMT_FLT && frame->data[0]) {
            const auto* d0 = reinterpret_cast<const float*>(frame->data[0]);
            for (int i = 0; i < nb * ch; i += step * ch) peak = std::max(peak, std::fabs(d0[i]));
        } else if (frame->format == AV_SAMPLE_FMT_S16P && frame->data[0]) {
            const auto* d0 = reinterpret_cast<const int16_t*>(frame->data[0]);
            for (int i = 0; i < nb; i += step) peak = std::max(peak, std::fabs(static_cast<float>(d0[i]) / 32768.0f));
        } else if (frame->format == AV_SAMPLE_FMT_S16 && frame->data[0]) {
            const auto* d0 = reinterpret_cast<const int16_t*>(frame->data[0]);
            for (int i = 0; i < nb * ch; i += step * ch) peak = std::max(peak, std::fabs(static_cast<float>(d0[i]) / 32768.0f));
        }
        return std::min(1.0f, peak);
    };

    if (durSec <= 180.0) {
        // Full sequential scan for clips up to 3 minutes (~10k packets max).
        int packetsDecoded = 0;
        constexpr int kMaxAudioPackets = 10000;
        while (av_read_frame(fc, p) >= 0 && packetsDecoded < kMaxAudioPackets) {
            if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                av_packet_unref(p);
                cleanup();
                outPeaks.clear();
                return false;
            }
            if (p->stream_index != aIdx) {
                av_packet_unref(p);
                continue;
            }
            ++packetsDecoded;
            if (avcodec_send_packet(dc, p) >= 0) {
                while (avcodec_receive_frame(dc, f) == 0) {
                    const int64_t ts = (f->best_effort_timestamp != AV_NOPTS_VALUE) ? f->best_effort_timestamp : f->pts;
                    const double sec = (ts != AV_NOPTS_VALUE) ? (static_cast<double>(ts) * tb) : 0.0;
                    const int bin = std::clamp(static_cast<int>((sec / durSec) * static_cast<double>(numBins)), 0, numBins - 1);
                    outPeaks[static_cast<size_t>(bin)] = std::max(outPeaks[static_cast<size_t>(bin)], measureFramePeak(f));
                }
            }
            av_packet_unref(p);
        }
    } else {
        // Long recordings (>3 min): sample evenly across all bins via fast index seeks.
        for (int b = 0; b < numBins; ++b) {
            if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                cleanup();
                outPeaks.clear();
                return false;
            }
            const double targetSec = ((static_cast<double>(b) + 0.5) / static_cast<double>(numBins)) * durSec;
            const int64_t seekTs = av_rescale_q(static_cast<int64_t>(targetSec * 1'000'000.0),
                                                AVRational{1, 1'000'000}, st->time_base);
            if (av_seek_frame(fc, aIdx, seekTs, AVSEEK_FLAG_BACKWARD) < 0) continue;
            avcodec_flush_buffers(dc);
            int gotAudioPkts = 0;
            int readLimit = 0;
            float binPeak = 0.0f;
            while (gotAudioPkts < 4 && readLimit < 64 && av_read_frame(fc, p) >= 0) {
                ++readLimit;
                if (p->stream_index != aIdx) {
                    av_packet_unref(p);
                    continue;
                }
                ++gotAudioPkts;
                if (avcodec_send_packet(dc, p) >= 0) {
                    while (avcodec_receive_frame(dc, f) == 0) {
                        binPeak = std::max(binPeak, measureFramePeak(f));
                    }
                }
                av_packet_unref(p);
            }
            outPeaks[static_cast<size_t>(b)] = binPeak;
        }
    }

    cleanup();
    float maxPeak = 0.0f;
    for (float v : outPeaks) maxPeak = std::max(maxPeak, v);
    if (maxPeak > 0.02f) {
        const float inv = 1.0f / maxPeak;
        for (float& v : outPeaks) v = std::min(1.0f, v * inv);
    }
    return true;
#else
    (void)inputPath;
    (void)numBins;
    (void)cancelFlag;
    return false;
#endif
}


ClipAudioPlayer::~ClipAudioPlayer() {
    Stop();
}

double ClipAudioPlayer::GetPlaybackSec() const noexcept {
    const double anchor = clockAnchorSec_.load(std::memory_order_acquire);
    if (anchor < 0.0) return -1.0;
#ifdef _WIN32
    const int64_t qpcUs = clockAnchorQpcUs_.load(std::memory_order_acquire);
    if (qpcUs > 0) {
        const int64_t deltaUs = std::clamp<int64_t>(NowMicroseconds() - qpcUs, 0, 250'000LL);
        return anchor + static_cast<double>(deltaUs) / 1'000'000.0;
    }
#endif
    return anchor;
}

void ClipAudioPlayer::Stop() {
    std::lock_guard<std::mutex> lock(lifecycleMutex_);
    stopFlag_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    clockAnchorQpcUs_.store(0, std::memory_order_release);
    clockAnchorSec_.store(-1.0, std::memory_order_release);
}

void ClipAudioPlayer::Start(const std::string& inputPath, double startSec, double endSec, bool muted) {
    std::lock_guard<std::mutex> lock(lifecycleMutex_);
    stopFlag_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    muted_.store(muted, std::memory_order_relaxed);
    clockAnchorQpcUs_.store(0, std::memory_order_release);
    clockAnchorSec_.store(-1.0, std::memory_order_release);
    stopFlag_.store(false, std::memory_order_release);
#if defined(_WIN32) && defined(FR_ENABLE_FFMPEG)
    if (inputPath.empty() || endSec <= startSec + 0.05) return;

    // Inline KSDATAFORMAT_SUBTYPE_IEEE_FLOAT ({00000003-0000-0010-8000-00aa00389b71}) to avoid INITGUID linker conflicts.
    static constexpr GUID kSubFormatIeeeFloat = {
        0x00000003u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
    };

    worker_ = std::thread([this, inputPath, startSec, endSec]() {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        AVFormatContext* fc = nullptr;
        AVCodecContext* dc = nullptr;
        AVFrame* f = nullptr;
        AVPacket* p = nullptr;
        WAVEFORMATEX* mixFmt = nullptr;
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devEnum;
        Microsoft::WRL::ComPtr<IMMDevice> dev;
        Microsoft::WRL::ComPtr<IAudioClient> client;
        Microsoft::WRL::ComPtr<IAudioRenderClient> render;
        Microsoft::WRL::ComPtr<IAudioClock> audioClock;

        auto cleanup = [&]() {
            clockAnchorQpcUs_.store(0, std::memory_order_release);
            clockAnchorSec_.store(-1.0, std::memory_order_release);
            if (client) client->Stop();
            audioClock.Reset();
            render.Reset();
            client.Reset();
            dev.Reset();
            devEnum.Reset();
            if (mixFmt) { CoTaskMemFree(mixFmt); mixFmt = nullptr; }
            if (p) av_packet_free(&p);
            if (f) av_frame_free(&f);
            if (dc) avcodec_free_context(&dc);
            if (fc) avformat_close_input(&fc);
            if (SUCCEEDED(comHr)) CoUninitialize();
        };

        if (avformat_open_input(&fc, inputPath.c_str(), nullptr, nullptr) < 0 || !fc ||
            avformat_find_stream_info(fc, nullptr) < 0) {
            cleanup();
            return;
        }
        const AVCodec* decoder = nullptr;
        const int aIdx = av_find_best_stream(fc, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
        if (aIdx < 0 || !decoder) {
            cleanup();
            return;
        }
        dc = avcodec_alloc_context3(decoder);
        if (!dc || avcodec_parameters_to_context(dc, fc->streams[aIdx]->codecpar) < 0 ||
            avcodec_open2(dc, decoder, nullptr) < 0) {
            cleanup();
            return;
        }
        f = av_frame_alloc();
        p = av_packet_alloc();
        if (!f || !p) {
            cleanup();
            return;
        }

        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devEnum))) ||
            FAILED(devEnum->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
            FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()))) ||
            FAILED(client->GetMixFormat(&mixFmt)) || !mixFmt) {
            cleanup();
            return;
        }

        bool isFloatOut = (mixFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
        if (mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22) {
            const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFmt);
            isFloatOut = (IsEqualGUID(ext->SubFormat, kSubFormatIeeeFloat) != 0);
        }
        const bool isPcm16Out = !isFloatOut && (mixFmt->wBitsPerSample == 16);
        if (!isFloatOut && !isPcm16Out) {
            cleanup();
            return;
        }

        const REFERENCE_TIME bufDur = 1'000'000LL;  // 100 ms shared-mode buffer
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, bufDur, 0, mixFmt, nullptr)) ||
            FAILED(client->GetService(IID_PPV_ARGS(&render)))) {
            cleanup();
            return;
        }
        UINT32 bufFrames = 0;
        if (FAILED(client->GetBufferSize(&bufFrames)) || bufFrames == 0) {
            cleanup();
            return;
        }
        UINT64 clockFreq = 0;
        if (SUCCEEDED(client->GetService(IID_PPV_ARGS(&audioClock))) && audioClock) {
            if (FAILED(audioClock->GetFrequency(&clockFreq)) || clockFreq == 0) {
                audioClock.Reset();
            }
        }
        if (FAILED(client->Start())) {
            cleanup();
            return;
        }
        double audioOriginSec = startSec;
        bool hasAudioOrigin = false;
        int64_t lastClockPollUs = 0;
        auto sampleAudioClock = [&](bool force) {
            if (!audioClock || clockFreq == 0) return;
            const int64_t nowUs = NowMicroseconds();
            if (!force && (nowUs - lastClockPollUs) < 40'000LL) return;
            UINT64 pos = 0;
            UINT64 qpc100ns = 0;
            if (SUCCEEDED(audioClock->GetPosition(&pos, &qpc100ns))) {
                lastClockPollUs = nowUs;
                const double sec = audioOriginSec + static_cast<double>(pos) / static_cast<double>(clockFreq);
                const int64_t stampUs = (qpc100ns > 0) ? static_cast<int64_t>(qpc100ns / 10ULL) : nowUs;
                clockAnchorQpcUs_.store(stampUs, std::memory_order_release);
                clockAnchorSec_.store(sec, std::memory_order_release);
            }
        };
        clockAnchorQpcUs_.store(NowMicroseconds(), std::memory_order_release);
        clockAnchorSec_.store(startSec, std::memory_order_release);

        const uint32_t outRate = std::max<uint32_t>(8000u, mixFmt->nSamplesPerSec);
        const uint16_t outCh = std::max<uint16_t>(1u, mixFmt->nChannels);
        const AVStream* st = fc->streams[aIdx];
        const double tb = av_q2d(st->time_base);

        if (startSec > 0.0) {
            const int64_t seekTs = av_rescale_q(
                static_cast<int64_t>(startSec * 1'000'000.0),
                AVRational{1, 1'000'000},
                st->time_base);
            av_seek_frame(fc, aIdx, seekTs, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(dc);
        }

        std::vector<float> interBuf;
        bool reachedEnd = false;

        auto pushFrameToWasapi = [&](const AVFrame* af) {
            if (!af || af->nb_samples <= 0) return;
            const int64_t ts = (af->best_effort_timestamp != AV_NOPTS_VALUE) ? af->best_effort_timestamp : af->pts;
            const double sec = (ts != AV_NOPTS_VALUE) ? (static_cast<double>(ts) * tb) : startSec;
            if (sec > endSec) {
                reachedEnd = true;
                return;
            }
            if (sec + 0.05 < startSec) return;
            if (!hasAudioOrigin) {
                hasAudioOrigin = true;
                audioOriginSec = std::max(0.0, sec);
                sampleAudioClock(true);
            }

            const uint32_t srcRate = static_cast<uint32_t>(std::max(8000, af->sample_rate));
            const int srcCh = std::max(1, af->ch_layout.nb_channels);
            const uint32_t srcFrames = static_cast<uint32_t>(af->nb_samples);
            const uint32_t dstFrames = (srcRate == outRate)
                                           ? srcFrames
                                           : static_cast<uint32_t>(
                                                 (static_cast<uint64_t>(srcFrames) * outRate + srcRate / 2u) / srcRate);
            if (dstFrames == 0) return;

            interBuf.resize(static_cast<size_t>(dstFrames) * outCh);
            const bool isMuted = muted_.load(std::memory_order_relaxed);
            if (isMuted) {
                std::fill(interBuf.begin(), interBuf.end(), 0.0f);
            } else {
                auto sampleAt = [&](uint32_t idx, int ch) -> float {
                    if (ch >= srcCh) {
                        // Map mono to front L/R (ch 0 & 1); keep surround/LFE channels silent for stereo/mono clips.
                        if (srcCh == 1 && ch == 1) ch = 0;
                        else return 0.0f;
                    }
                    if (af->format == AV_SAMPLE_FMT_FLTP && af->extended_data && af->extended_data[ch]) {
                        return reinterpret_cast<const float*>(af->extended_data[ch])[idx];
                    }
                    if (af->format == AV_SAMPLE_FMT_FLT && af->data[0]) {
                        return reinterpret_cast<const float*>(af->data[0])[idx * static_cast<uint32_t>(srcCh) + static_cast<uint32_t>(ch)];
                    }
                    if (af->format == AV_SAMPLE_FMT_S16P && af->extended_data && af->extended_data[ch]) {
                        return static_cast<float>(reinterpret_cast<const int16_t*>(af->extended_data[ch])[idx]) / 32768.0f;
                    }
                    if (af->format == AV_SAMPLE_FMT_S16 && af->data[0]) {
                        return static_cast<float>(reinterpret_cast<const int16_t*>(af->data[0])[idx * static_cast<uint32_t>(srcCh) + static_cast<uint32_t>(ch)]) / 32768.0f;
                    }
                    return 0.0f;
                };

                if (srcRate == outRate) {
                    for (uint32_t i = 0; i < srcFrames; ++i) {
                        const size_t row = static_cast<size_t>(i) * outCh;
                        for (uint16_t c = 0; c < outCh; ++c) {
                            interBuf[row + c] = std::clamp(sampleAt(i, static_cast<int>(c)), -1.0f, 1.0f);
                        }
                    }
                } else {
                    const double ratio = static_cast<double>(srcFrames) / static_cast<double>(dstFrames);
                    for (uint32_t i = 0; i < dstFrames; ++i) {
                        const double pos = static_cast<double>(i) * ratio;
                        const uint32_t i0 = std::min(srcFrames - 1u, static_cast<uint32_t>(pos));
                        const uint32_t i1 = std::min(srcFrames - 1u, i0 + 1u);
                        const float frac = static_cast<float>(pos - static_cast<double>(i0));
                        for (uint16_t c = 0; c < outCh; ++c) {
                            const float s0 = sampleAt(i0, static_cast<int>(c));
                            const float s1 = sampleAt(i1, static_cast<int>(c));
                            interBuf[static_cast<size_t>(i) * outCh + c] = std::clamp(s0 + (s1 - s0) * frac, -1.0f, 1.0f);
                        }
                    }
                }
            }

            uint32_t written = 0;
            while (written < dstFrames && !stopFlag_.load(std::memory_order_acquire)) {
                sampleAudioClock(false);
                UINT32 padding = 0;
                if (FAILED(client->GetCurrentPadding(&padding))) break;
                const UINT32 avail = (bufFrames > padding) ? (bufFrames - padding) : 0u;
                if (avail == 0) {
                    Sleep(5);
                    continue;
                }
                const UINT32 chunk = std::min<UINT32>(avail, dstFrames - written);
                BYTE* dstPtr = nullptr;
                if (FAILED(render->GetBuffer(chunk, &dstPtr)) || !dstPtr) break;
                if (isFloatOut) {
                    std::memcpy(dstPtr,
                                interBuf.data() + static_cast<size_t>(written) * outCh,
                                static_cast<size_t>(chunk) * outCh * sizeof(float));
                } else {
                    auto* dst16 = reinterpret_cast<int16_t*>(dstPtr);
                    const size_t total = static_cast<size_t>(chunk) * outCh;
                    const float* srcF = interBuf.data() + static_cast<size_t>(written) * outCh;
                    for (size_t k = 0; k < total; ++k) {
                        dst16[k] = static_cast<int16_t>(std::clamp(srcF[k], -1.0f, 1.0f) * 32767.0f);
                    }
                }
                render->ReleaseBuffer(chunk, 0);
                written += chunk;
            }
        };

        while (!reachedEnd && !stopFlag_.load(std::memory_order_acquire) && av_read_frame(fc, p) >= 0) {
            if (p->stream_index != aIdx) {
                av_packet_unref(p);
                continue;
            }
            if (avcodec_send_packet(dc, p) >= 0) {
                while (!reachedEnd && !stopFlag_.load(std::memory_order_acquire) && avcodec_receive_frame(dc, f) == 0) {
                    pushFrameToWasapi(f);
                }
            }
            av_packet_unref(p);
        }

        // Drain remaining ~100 ms buffered in WASAPI so the end of the clip is never abruptly clipped.
        for (int drainWait = 0; drainWait < 40 && !stopFlag_.load(std::memory_order_acquire); ++drainWait) {
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding)) || padding == 0) break;
            sampleAudioClock(false);
            Sleep(5);
        }

        cleanup();
    });
#else
    (void)inputPath; (void)startSec; (void)endSec;
#endif
}

}  // namespace fr

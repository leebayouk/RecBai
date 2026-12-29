#include "audio/wasapi_capture.h"
#include "util/clock.h"

#include <Windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <propidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <future>
#include <string>
#include <vector>

namespace fr {
namespace {

// Inline PKEY_Device_FriendlyName ({a45c254e-df1c-4efd-8020-67d146a850e0}, 14) to avoid INITGUID linker conflicts.
constexpr PROPERTYKEY kPkeyDeviceFriendlyName = {
    {0xa45c254eu, 0xdf1cu, 0x4efdu, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
    14u
};

HRESULT OpenEndpointDevice(IMMDeviceEnumerator* enumerator,
                           bool loopback,
                           const std::wstring& deviceId,
                           IMMDevice** outDevice) {
    if (!enumerator || !outDevice) return E_INVALIDARG;
    if (!deviceId.empty()) {
        if (SUCCEEDED(enumerator->GetDevice(deviceId.c_str(), outDevice)) && *outDevice) {
            DWORD state = 0;
            if (SUCCEEDED((*outDevice)->GetState(&state)) && state == DEVICE_STATE_ACTIVE) {
                return S_OK;
            }
            (*outDevice)->Release();
            *outDevice = nullptr;
        }
    }
    return enumerator->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, outDevice);
}

}  // namespace

std::vector<AudioDeviceInfo> ListAudioDevices(bool loopback) {
    std::vector<AudioDeviceInfo> list;
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool comOwned = SUCCEEDED(comHr);

    {
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                       IID_PPV_ARGS(&enumerator)))) {
            Microsoft::WRL::ComPtr<IMMDeviceCollection> collection;
            if (SUCCEEDED(enumerator->EnumAudioEndpoints(loopback ? eRender : eCapture,
                                                         DEVICE_STATE_ACTIVE, &collection)) &&
                collection) {
                UINT count = 0;
                if (SUCCEEDED(collection->GetCount(&count))) {
                    for (UINT i = 0; i < count; ++i) {
                        Microsoft::WRL::ComPtr<IMMDevice> dev;
                        if (FAILED(collection->Item(i, &dev)) || !dev) continue;

                        LPWSTR idPtr = nullptr;
                        if (FAILED(dev->GetId(&idPtr)) || !idPtr) continue;
                        std::wstring devId(idPtr);
                        CoTaskMemFree(idPtr);

                        std::wstring friendlyName = L"Audio Device";
                        Microsoft::WRL::ComPtr<IPropertyStore> props;
                        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
                            PROPVARIANT var{};
                            PropVariantInit(&var);
                            if (SUCCEEDED(props->GetValue(kPkeyDeviceFriendlyName, &var)) &&
                                var.vt == VT_LPWSTR && var.pwszVal) {
                                friendlyName = var.pwszVal;
                            }
                            PropVariantClear(&var);
                        }
                        list.push_back(AudioDeviceInfo{std::move(devId), std::move(friendlyName)});
                    }
                }
            }
        }
    }

    if (comOwned) {
        CoUninitialize();
    }
    return list;
}

WasapiCapture::~WasapiCapture() {
    Stop();
}

bool WasapiCapture::Start(bool loopback,
                          ChunkCallback onChunk,
                          const std::wstring& deviceId,
                          BufferAcquireCallback acquireBuffer) {
    Stop();

    {
        Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(&enumerator)))) {
            return false;
        }

        Microsoft::WRL::ComPtr<IMMDevice> device;
        if (FAILED(OpenEndpointDevice(enumerator.Get(), loopback, deviceId, &device)) || !device) {
            return false;
        }

        Microsoft::WRL::ComPtr<IAudioClient> client;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
            return false;
        }

        WAVEFORMATEX* mixFmt = nullptr;
        if (FAILED(client->GetMixFormat(&mixFmt)) || !mixFmt) {
            return false;
        }

        format_.sampleRate = mixFmt->nSamplesPerSec;
        format_.channels = mixFmt->nChannels;
        format_.bitsPerSample = mixFmt->wBitsPerSample;
        format_.isFloat = (mixFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                           mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE);
        CoTaskMemFree(mixFmt);
    }

    paused_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    std::promise<bool> readyPromise;
    auto readyFuture = readyPromise.get_future();

    worker_ = std::thread([this, loopback, deviceId, cb = std::move(onChunk),
                           acqBuf = std::move(acquireBuffer),
                           ready = std::move(readyPromise)]() mutable {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool comOwned = SUCCEEDED(comHr);
        MmcssGuard mmcss(L"Pro Audio");

        bool signaledReady = false;
        auto signalReady = [&](bool ok) {
            if (!signaledReady) {
                signaledReady = true;
                ready.set_value(ok);
            }
        };

        {
            Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
            Microsoft::WRL::ComPtr<IMMDevice> device;
            Microsoft::WRL::ComPtr<IAudioClient> client;
            Microsoft::WRL::ComPtr<IAudioCaptureClient> captureClient;
            Microsoft::WRL::ComPtr<IAudioClient> silenceClient;
            Microsoft::WRL::ComPtr<IAudioRenderClient> silenceRender;
            HANDLE audioEvent = nullptr;

            auto cleanup = [&]() {
                if (silenceClient) silenceClient->Stop();
                if (client) client->Stop();
                if (audioEvent) {
                    CloseHandle(audioEvent);
                    audioEvent = nullptr;
                }
                silenceRender.Reset();
                silenceClient.Reset();
                captureClient.Reset();
                client.Reset();
                device.Reset();
                enumerator.Reset();
            };

            bool useEventMode = true;

            if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                        IID_PPV_ARGS(&enumerator))) ||
                FAILED(OpenEndpointDevice(enumerator.Get(), loopback, deviceId, &device)) ||
                FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
                cleanup();
                signalReady(false);
                if (comOwned) CoUninitialize();
                return;
            }

            WAVEFORMATEX* mixFmt = nullptr;
            if (FAILED(client->GetMixFormat(&mixFmt)) || !mixFmt) {
                cleanup();
                signalReady(false);
                if (comOwned) CoUninitialize();
                return;
            }

            DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
            if (loopback) {
                streamFlags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
            }

            const uint16_t channels = mixFmt->nChannels;
            const uint16_t bitsPerSample = mixFmt->wBitsPerSample;
            bool isFloatPcm = (mixFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
            if (mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22) {
                static constexpr GUID kSubTypeIeeeFloat = {
                    0x00000003u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}
                };
                const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFmt);
                isFloatPcm = (IsEqualGUID(ext->SubFormat, kSubTypeIeeeFloat) != 0);
            }

            format_.sampleRate = mixFmt->nSamplesPerSec;
            format_.channels = channels;
            format_.bitsPerSample = bitsPerSample;
            format_.isFloat = isFloatPcm;

            REFERENCE_TIME defaultPeriod = 0;
            if (SUCCEEDED(client->GetDevicePeriod(&defaultPeriod, nullptr)) && defaultPeriod > 0) {
                defaultPeriod *= 2;
            }
            const REFERENCE_TIME minPeriod = loopback ? 100'000LL : 200'000LL;
            const REFERENCE_TIME bufferDuration = std::max<REFERENCE_TIME>(minPeriod, defaultPeriod);

            HRESULT initHr = client->Initialize(
                AUDCLNT_SHAREMODE_SHARED, streamFlags, bufferDuration, 0, mixFmt, nullptr);
            if (FAILED(initHr) && loopback) {
                useEventMode = false;
                client.Reset();
                if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
                    initHr = client->Initialize(
                        AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, bufferDuration, 0, mixFmt, nullptr);
                }
            }

            if (SUCCEEDED(initHr) && loopback) {
                if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &silenceClient)) &&
                    SUCCEEDED(silenceClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, bufferDuration, 0, mixFmt, nullptr)) &&
                    SUCCEEDED(silenceClient->GetService(IID_PPV_ARGS(&silenceRender)))) {
                    UINT32 silBufFrames = 0;
                    BYTE* silData = nullptr;
                    if (SUCCEEDED(silenceClient->GetBufferSize(&silBufFrames)) && silBufFrames > 0 &&
                        SUCCEEDED(silenceRender->GetBuffer(silBufFrames, &silData))) {
                        silenceRender->ReleaseBuffer(silBufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
                    }
                    if (FAILED(silenceClient->Start())) {
                        silenceRender.Reset();
                        silenceClient.Reset();
                    }
                } else {
                    silenceRender.Reset();
                    silenceClient.Reset();
                }
            }

            CoTaskMemFree(mixFmt);

            if (FAILED(initHr)) {
                cleanup();
                signalReady(false);
                if (comOwned) CoUninitialize();
                return;
            }

            if (useEventMode) {
                audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                if (!audioEvent || FAILED(client->SetEventHandle(audioEvent))) {
                    cleanup();
                    signalReady(false);
                    if (comOwned) CoUninitialize();
                    return;
                }
            }
            if (FAILED(client->GetService(IID_PPV_ARGS(&captureClient))) ||
                FAILED(client->Start())) {
                cleanup();
                signalReady(false);
                if (comOwned) CoUninitialize();
                return;
            }

            signalReady(true);

            while (running_.load(std::memory_order_acquire)) {
                if (useEventMode) {
                    const DWORD waitRes = WaitForSingleObject(audioEvent, 50);
                    if (waitRes != WAIT_OBJECT_0 && waitRes != WAIT_TIMEOUT) {
                        break;
                    }
                } else {
                    Sleep(5);
                }

                UINT32 packetFrames = 0;
                while (SUCCEEDED(captureClient->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
                    BYTE* data = nullptr;
                    UINT32 numFrames = 0;
                    DWORD flags = 0;
                    UINT64 qpcPos100ns = 0;
                    if (FAILED(captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, &qpcPos100ns))) {
                        break;
                    }

                    if (numFrames > 0 && !paused_.load(std::memory_order_acquire) && cb) {
                        const int64_t nowUs = NowMicroseconds();
                        const int64_t pktDurUs = (static_cast<int64_t>(numFrames) * 1'000'000LL) /
                                                 std::max<int64_t>(1, format_.sampleRate);
                        int64_t chunkStartUs = nowUs - pktDurUs;
                        if (qpcPos100ns > 0) {
                            const int64_t hwUs = static_cast<int64_t>(qpcPos100ns / 10ULL);
                            // Never accept future DAC playout timestamps in loopback mode (which push audio late
                            // by +20..50 ms in rhythm games); only use hwUs when it is within [-80 ms, +2 ms] of capture start.
                            if (hwUs <= chunkStartUs + 2'000LL && hwUs >= nowUs - 80'000LL) {
                                chunkStartUs = hwUs;
                            }
                        }

                        AudioChunk chunk{};
                        if (acqBuf) {
                            acqBuf(chunk.samples);
                        }
                        chunk.timestampUs = chunkStartUs;
                        chunk.frameCount = numFrames;
                        const size_t sampleCount = static_cast<size_t>(numFrames) * channels;
                        chunk.samples.resize(sampleCount);

                        if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data) {
                            std::memset(chunk.samples.data(), 0, sampleCount * sizeof(float));
                        } else if (isFloatPcm && bitsPerSample == 32) {
                            std::memcpy(chunk.samples.data(), data, sampleCount * sizeof(float));
                        } else if (bitsPerSample == 16) {
                            const auto* src = reinterpret_cast<const int16_t*>(data);
                            for (size_t i = 0; i < sampleCount; ++i) {
                                chunk.samples[i] = static_cast<float>(src[i]) / 32768.0f;
                            }
                        } else if (bitsPerSample == 24) {
                            for (size_t i = 0; i < sampleCount; ++i) {
                                const int32_t v = (static_cast<int32_t>(data[i * 3]) << 8) |
                                                  (static_cast<int32_t>(data[i * 3 + 1]) << 16) |
                                                  (static_cast<int32_t>(data[i * 3 + 2]) << 24);
                                chunk.samples[i] = static_cast<float>(v >> 8) / 8388608.0f;
                            }
                        } else if (bitsPerSample == 32) {
                            const auto* src = reinterpret_cast<const int32_t*>(data);
                            for (size_t i = 0; i < sampleCount; ++i) {
                                chunk.samples[i] = static_cast<float>(static_cast<double>(src[i]) / 2147483648.0);
                            }
                        } else {
                            std::memset(chunk.samples.data(), 0, sampleCount * sizeof(float));
                        }
                        cb(std::move(chunk));
                    }

                    captureClient->ReleaseBuffer(numFrames);
                }
            }

            cleanup();
        }

        if (comOwned) {
            CoUninitialize();
        }
    });

    if (!readyFuture.get()) {
        Stop();
        return false;
    }
    return true;
}

void WasapiCapture::Stop() {
    running_.store(false, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
}

}  // namespace fr

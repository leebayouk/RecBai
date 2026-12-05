#include "audio/wasapi_capture.h"
#include "util/clock.h"

#include <Windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>

namespace fr {

WasapiCapture::~WasapiCapture() {
    Stop();
}

bool WasapiCapture::Start(bool loopback, SpscQueue<AudioChunk>& outQueue) {
    Stop();

    // Probe default endpoint mix format synchronously so the muxer knows sample rate & channels.
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator),
                                  nullptr,
                                  CLSCTX_ALL,
                                  IID_PPV_ARGS(&enumerator));
    if (FAILED(hr)) {
        std::fprintf(stderr, "[WasapiCapture] CoCreateInstance(MMDeviceEnumerator) failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
        return false;
    }

    Microsoft::WRL::ComPtr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, &device);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[WasapiCapture] GetDefaultAudioEndpoint failed: 0x%08X\n",
                     static_cast<unsigned>(hr));
        return false;
    }

    Microsoft::WRL::ComPtr<IAudioClient> client;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
    if (FAILED(hr)) {
        return false;
    }

    WAVEFORMATEX* mixFmt = nullptr;
    hr = client->GetMixFormat(&mixFmt);
    if (FAILED(hr) || !mixFmt) {
        return false;
    }

    format_.sampleRate = mixFmt->nSamplesPerSec;
    format_.channels = mixFmt->nChannels;
    format_.bitsPerSample = mixFmt->wBitsPerSample;
    format_.isFloat = (mixFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                       mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE);
    CoTaskMemFree(mixFmt);

    dropped_.store(0, std::memory_order_relaxed);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&WasapiCapture::CaptureLoop, this, loopback, &outQueue);
    return true;
}

void WasapiCapture::Stop() {
    running_.store(false, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void WasapiCapture::CaptureLoop(bool loopback, SpscQueue<AudioChunk>* outQueue) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comOwned = SUCCEEDED(comHr);
    MmcssGuard mmcss(L"Pro Audio");

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    Microsoft::WRL::ComPtr<IMMDevice> device;
    Microsoft::WRL::ComPtr<IAudioClient> client;
    Microsoft::WRL::ComPtr<IAudioCaptureClient> captureClient;
    HANDLE audioEvent = nullptr;

    auto cleanup = [&]() {
        if (client) {
            client->Stop();
        }
        if (audioEvent) {
            CloseHandle(audioEvent);
            audioEvent = nullptr;
        }
        if (comOwned) {
            CoUninitialize();
        }
    };

    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, &device)) ||
        FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
        cleanup();
        return;
    }

    WAVEFORMATEX* mixFmt = nullptr;
    if (FAILED(client->GetMixFormat(&mixFmt)) || !mixFmt) {
        cleanup();
        return;
    }

    DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    if (loopback) {
        streamFlags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    }

    // 20 ms shared-mode buffer keeps latency low without CPU polling.
    const REFERENCE_TIME bufferDuration = 200'000;
    const HRESULT initHr = client->Initialize(
        AUDCLNT_SHAREMODE_SHARED, streamFlags, bufferDuration, 0, mixFmt, nullptr);
    const uint16_t channels = mixFmt->nChannels;
    CoTaskMemFree(mixFmt);

    if (FAILED(initHr)) {
        std::fprintf(stderr, "[WasapiCapture] IAudioClient::Initialize failed: 0x%08X\n",
                     static_cast<unsigned>(initHr));
        cleanup();
        return;
    }

    audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!audioEvent || FAILED(client->SetEventHandle(audioEvent)) ||
        FAILED(client->GetService(IID_PPV_ARGS(&captureClient))) ||
        FAILED(client->Start())) {
        cleanup();
        return;
    }

    while (running_.load(std::memory_order_acquire)) {
        const DWORD waitRes = WaitForSingleObject(audioEvent, 50);
        if (waitRes != WAIT_OBJECT_0 && waitRes != WAIT_TIMEOUT) {
            break;
        }

        UINT32 packetFrames = 0;
        while (SUCCEEDED(captureClient->GetNextPacketSize(&packetFrames)) && packetFrames > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;
            if (FAILED(captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr))) {
                break;
            }

            if (numFrames > 0) {
                AudioChunk chunk{};
                chunk.timestampUs = NowMicroseconds();
                chunk.frameCount = numFrames;
                chunk.samples.resize(static_cast<size_t>(numFrames) * channels);

                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || !data) {
                    std::memset(chunk.samples.data(), 0, chunk.samples.size() * sizeof(float));
                } else {
                    std::memcpy(chunk.samples.data(), data, chunk.samples.size() * sizeof(float));
                }

                if (!outQueue->TryPush(std::move(chunk))) {
                    dropped_.fetch_add(1, std::memory_order_relaxed);
                }
            }

            captureClient->ReleaseBuffer(numFrames);
        }
    }

    cleanup();
}

}  // namespace fr

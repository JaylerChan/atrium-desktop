#include "spectrum.h"
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <ks.h>
#include <ksmedia.h>
#include <winrt/base.h>
#include <algorithm>
#include <cstring>
#include <string>

namespace atrium::wallpaper {
namespace {
std::wstring DeviceId(IMMDevice* device)
{
    LPWSTR id = nullptr;
    winrt::check_hresult(device->GetId(&id));
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> holder(id, CoTaskMemFree);
    return id;
}
} // namespace

struct PlaybackSpectrum::Stream {
    winrt::com_ptr<IMMDeviceEnumerator> devices;
    winrt::com_ptr<IAudioClient> client;
    winrt::com_ptr<IAudioCaptureClient> reader;
    std::wstring deviceId;
    Analyzer analyzer;
    unsigned sampleRate{};
    WORD stride{}, channels{};
    bool floating{}, silent = true;
    ULONGLONG checkDeviceAt{}, lastData{};

    winrt::com_ptr<IMMDevice> Speakers()
    {
        winrt::com_ptr<IMMDevice> device;
        winrt::check_hresult(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, device.put()));
        return device;
    }

    Stream()
    {
        winrt::check_hresult(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(devices.put())));
        auto device = Speakers();
        deviceId = DeviceId(device.get());
        winrt::check_hresult(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.put_void()));
        WAVEFORMATEX* raw = nullptr;
        winrt::check_hresult(client->GetMixFormat(&raw));
        std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> fmt(raw, CoTaskMemFree);
        const auto ext = fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) ?
                             reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(raw) :
                             nullptr;
        floating = fmt->wBitsPerSample == 32 && (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT || (ext && ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
        const bool pcm = fmt->wBitsPerSample == 16 && (fmt->wFormatTag == WAVE_FORMAT_PCM || (ext && ext->SubFormat == KSDATAFORMAT_SUBTYPE_PCM));
        channels = fmt->nChannels;
        sampleRate = fmt->nSamplesPerSec;
        stride = fmt->nBlockAlign;
        if ((!pcm && !floating) || !sampleRate || !channels || stride < channels * (floating ? 4u : 2u))
            winrt::throw_hresult(AUDCLNT_E_UNSUPPORTED_FORMAT);
        winrt::check_hresult(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, raw, nullptr));
        winrt::check_hresult(client->GetService(IID_PPV_ARGS(reader.put())));
        winrt::check_hresult(client->Start());
        checkDeviceAt = GetTickCount64() + 4000;
    }
    ~Stream()
    {
        if (client)
            client->Stop();
    }

    float Sample(const BYTE* frame, unsigned channel) const
    {
        if (!frame)
            return 0.0f;
        if (floating) {
            float value;
            std::memcpy(&value, frame + 4 * channel, sizeof(value));
            return value;
        }
        short value;
        std::memcpy(&value, frame + 2 * channel, sizeof(value));
        return static_cast<float>(value) / 32768.0f;
    }

    std::optional<Spectrum> Read()
    {
        const auto now = GetTickCount64();
        if (now >= checkDeviceAt) {
            checkDeviceAt = now + 4000;
            if (deviceId != DeviceId(Speakers().get()))
                winrt::throw_hresult(AUDCLNT_E_DEVICE_INVALIDATED);
        }
        bool received = false;
        for (int n = 0; n < 32; ++n) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            const HRESULT hr = reader->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
            if (hr == AUDCLNT_S_BUFFER_EMPTY)
                break;
            winrt::check_hresult(hr);
            if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)
                analyzer = {};
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                data = nullptr;
            for (UINT32 i = 0; i < frames; ++i) {
                const auto ptr = data ? data + static_cast<size_t>(i) * stride : nullptr;
                analyzer.Push(Sample(ptr, 0), Sample(ptr, channels > 1 ? 1 : 0));
            }
            winrt::check_hresult(reader->ReleaseBuffer(frames));
            received = received || data != nullptr;
        }
        if (!received && now - lastData < 100)
            return {};
        if (received)
            lastData = now;
        auto result = received ? analyzer.Analyze(sampleRate) : Spectrum{};
        const bool quiet = *std::max_element(result.begin(), result.end()) < 0.0001f;
        if (quiet && silent)
            return {};
        silent = quiet;
        if (!received)
            analyzer = {};
        return result;
    }
};

PlaybackSpectrum::PlaybackSpectrum() = default;
PlaybackSpectrum::~PlaybackSpectrum() = default;
bool PlaybackSpectrum::Ready() const { return stream_ != nullptr; }

std::optional<Spectrum> PlaybackSpectrum::Poll()
{
    if (GetTickCount64() < retryAt_)
        return {};
    try {
        if (!stream_)
            stream_ = std::make_unique<Stream>();
        return stream_->Read();
    } catch (...) {
        stream_.reset();
        retryAt_ = GetTickCount64() + 4000;
        return Spectrum{};
    }
}
} // namespace atrium::wallpaper

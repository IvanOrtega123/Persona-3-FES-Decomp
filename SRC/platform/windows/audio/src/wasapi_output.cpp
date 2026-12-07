#include "p3fes/platform/wasapi_output.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <deque>
#include <mutex>
#include <thread>

namespace p3fes::platform {

namespace {

constexpr std::uint32_t kRate = 48000;
constexpr std::size_t kMaxQueuedFrames = kRate / 2; // half a second

template <typename T>
void release(T*& p)
{
    if (p) p->Release();
    p = nullptr;
}

class WasapiOutput final : public sound::AudioDevice {
public:
    ~WasapiOutput() override
    {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
    }

    bool open(std::string* error)
    {
        // The render thread owns every COM object; open waits for its result.
        std::promise<std::string> started;
        auto result = started.get_future();
        thread_ = std::thread([this, &started] { run(started); });
        const std::string why = result.get();
        if (!why.empty()) {
            if (thread_.joinable()) thread_.join();
            if (error) *error = why;
            return false;
        }
        return true;
    }

    void submit(std::span<const std::int16_t> stereo) override
    {
        std::lock_guard lock(mutex_);
        queue_.insert(queue_.end(), stereo.begin(), stereo.end());
        const std::size_t frames = queue_.size() / 2;
        if (frames > kMaxQueuedFrames) {
            const std::size_t drop = frames - kMaxQueuedFrames;
            queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(drop * 2));
            dropped_ += drop;
        }
    }
    [[nodiscard]] std::uint64_t underruns() const override { return underruns_; }
    [[nodiscard]] std::uint64_t dropped() const override { return dropped_; }

private:
    void run(std::promise<std::string>& started)
    {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        IAudioClient* client = nullptr;
        IAudioRenderClient* render = nullptr;
        auto cleanup = [&] {
            release(render);
            release(client);
            release(device);
            release(enumerator);
            if (SUCCEEDED(co)) CoUninitialize();
        };
        auto fail = [&](const char* what, HRESULT hr) {
            char b[96];
            std::snprintf(b, sizeof b, "WASAPI: %s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
            cleanup();
            started.set_value(b);
        };
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                      reinterpret_cast<void**>(&enumerator));
        if (FAILED(hr)) return fail("device enumerator", hr);
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(hr)) return fail("default render device", hr);
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        if (FAILED(hr)) return fail("audio client", hr);
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM;
        fmt.nChannels = 2;
        fmt.nSamplesPerSec = kRate;
        fmt.wBitsPerSample = 16;
        fmt.nBlockAlign = 4;
        fmt.nAvgBytesPerSec = kRate * 4;
        constexpr REFERENCE_TIME kBuffer = 1'000'000; // 100 ms, in 100 ns units
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, kBuffer,
                                0, &fmt, nullptr);
        if (FAILED(hr)) return fail("initialize (48 kHz stereo 16-bit)", hr);
        UINT32 bufferFrames = 0;
        client->GetBufferSize(&bufferFrames);
        hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
        if (FAILED(hr)) return fail("render client", hr);
        hr = client->Start();
        if (FAILED(hr)) return fail("start", hr);
        started.set_value({});

        while (!stop_) {
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) break;
            const UINT32 space = bufferFrames - padding;
            if (space > 0) {
                BYTE* data = nullptr;
                if (FAILED(render->GetBuffer(space, &data))) break;
                auto* out = reinterpret_cast<std::int16_t*>(data);
                std::size_t got = 0;
                {
                    std::lock_guard lock(mutex_);
                    got = std::min<std::size_t>(space, queue_.size() / 2);
                    std::copy_n(queue_.begin(), got * 2, out);
                    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(got * 2));
                }
                if (got < space) {
                    std::fill(out + got * 2, out + static_cast<std::size_t>(space) * 2, std::int16_t{0});
                    if (playing_) ++underruns_;
                }
                if (got > 0) playing_ = true;
                render->ReleaseBuffer(space, 0);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        client->Stop();
        cleanup();
    }

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::deque<std::int16_t> queue_;
    std::atomic<std::uint64_t> underruns_{0}, dropped_{0};
    bool playing_ = false;
};

} // namespace

std::unique_ptr<sound::AudioDevice> openWasapiOutput(std::string* error)
{
    auto out = std::make_unique<WasapiOutput>();
    if (!out->open(error)) return nullptr;
    return out;
}

} // namespace p3fes::platform

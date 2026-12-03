// wasapi_common.h — WASAPI exclusive-mode helpers shared by the driver and the panel.
#pragma once
#include "settings.h"

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <vector>

namespace fa {

struct DeviceInfo {
    std::wstring id;
    std::wstring name;
};

struct ComInit {
    HRESULT hr;
    explicit ComInit(DWORD model = COINIT_MULTITHREADED) { hr = CoInitializeEx(nullptr, model); }
    ~ComInit() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

std::vector<DeviceInfo> EnumDevices(bool capture);
std::wstring GetDeviceName(const std::wstring& id);
std::wstring PickDefaultDevice(bool capture);

WAVEFORMATEXTENSIBLE MakeWfx(uint32_t rate, DevFmt fmt, uint32_t channels);
REFERENCE_TIME FramesToHns(uint32_t frames, uint32_t rate);
std::wstring HrText(HRESULT hr);

// Is this exact format accepted by the endpoint in exclusive mode?
bool IsFormatSupportedExclusive(const std::wstring& deviceId, const WAVEFORMATEXTENSIBLE& wfx);
// Smallest exclusive period the endpoint accepts, in frames at `rate`. 0 on failure.
uint32_t MinPeriodFrames(const std::wstring& deviceId, uint32_t rate);

// Cheap capability prober: one IAudioClient, many IsFormatSupported() questions.
class ExclusiveProbe {
public:
    ~ExclusiveProbe();
    bool Open(const std::wstring& deviceId);
    bool IsOpen() const { return client_ != nullptr; }
    bool Supports(uint32_t rate, DevFmt fmt, uint32_t channels) const;
    bool SupportsAnyFormat(uint32_t rate, uint32_t channels) const;
    uint32_t MinFrames(uint32_t rate) const; // 0 if unknown

private:
    IAudioClient* client_ = nullptr;
};

// One event-driven exclusive-mode stream (render or capture).
class ExclusiveStream {
public:
    ~ExclusiveStream() { Close(); }
    // Opens and initialises the stream. `evt` may be null for a dry run (probing).
    // On success `frames` holds the real (aligned) buffer size, which may differ from the request.
    HRESULT Open(const std::wstring& deviceId, bool capture, const WAVEFORMATEXTENSIBLE& wfx,
                 uint32_t requestedFrames, HANDLE evt);
    void Close();
    HRESULT Start() { return client ? client->Start() : E_POINTER; }
    HRESULT Stop() { return client ? client->Stop() : E_POINTER; }
    HRESULT Reset() { return client ? client->Reset() : E_POINTER; }

    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    IAudioCaptureClient* cap = nullptr;
    uint32_t frames = 0;
    uint32_t rate = 0;
    uint32_t blockAlign = 0;
    REFERENCE_TIME streamLatencyHns = 0;
};

} // namespace fa

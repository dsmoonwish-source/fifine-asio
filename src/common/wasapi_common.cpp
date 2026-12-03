#include "wasapi_common.h"

#include <propidl.h>

#include <cstdio>
#include <cwchar>
#include <cwctype>

namespace fa {

// Own copies of the GUIDs/keys so we don't depend on ksmedia.h / initguid ordering.
static const GUID kSubPcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kSubFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const PROPERTYKEY kKeyFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

template <class T>
static void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

static HRESULT CreateEnumerator(IMMDeviceEnumerator** out) {
    return CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                            (void**)out);
}

static std::wstring ReadFriendlyName(IMMDevice* dev) {
    std::wstring name;
    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && ps) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(kKeyFriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal) name = v.pwszVal;
        PropVariantClear(&v);
        ps->Release();
    }
    return name;
}

std::vector<DeviceInfo> EnumDevices(bool capture) {
    std::vector<DeviceInfo> out;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CreateEnumerator(&en))) return out;
    IMMDeviceCollection* col = nullptr;
    if (SUCCEEDED(en->EnumAudioEndpoints(capture ? eCapture : eRender, DEVICE_STATE_ACTIVE, &col)) && col) {
        UINT n = 0;
        col->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* dev = nullptr;
            if (FAILED(col->Item(i, &dev)) || !dev) continue;
            LPWSTR id = nullptr;
            if (SUCCEEDED(dev->GetId(&id)) && id) {
                DeviceInfo di;
                di.id = id;
                di.name = ReadFriendlyName(dev);
                if (di.name.empty()) di.name = di.id;
                out.push_back(di);
                CoTaskMemFree(id);
            }
            dev->Release();
        }
        col->Release();
    }
    en->Release();
    return out;
}

std::wstring GetDeviceName(const std::wstring& id) {
    std::wstring name;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CreateEnumerator(&en))) return name;
    IMMDevice* dev = nullptr;
    if (SUCCEEDED(en->GetDevice(id.c_str(), &dev)) && dev) {
        name = ReadFriendlyName(dev);
        dev->Release();
    }
    en->Release();
    return name;
}

static bool ContainsNoCase(const std::wstring& hay, const wchar_t* needle) {
    std::wstring h = hay, n = needle;
    for (auto& c : h) c = (wchar_t)towlower(c);
    for (auto& c : n) c = (wchar_t)towlower(c);
    return h.find(n) != std::wstring::npos;
}

std::wstring PickDefaultDevice(bool capture) {
    auto list = EnumDevices(capture);
    for (auto& d : list)
        if (ContainsNoCase(d.name, L"ampli") || ContainsNoCase(d.name, L"fifine")) return d.id;
    IMMDeviceEnumerator* en = nullptr;
    std::wstring id;
    if (SUCCEEDED(CreateEnumerator(&en))) {
        IMMDevice* dev = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(capture ? eCapture : eRender, eConsole, &dev)) && dev) {
            LPWSTR s = nullptr;
            if (SUCCEEDED(dev->GetId(&s)) && s) {
                id = s;
                CoTaskMemFree(s);
            }
            dev->Release();
        }
        en->Release();
    }
    if (id.empty() && !list.empty()) id = list[0].id;
    return id;
}

WAVEFORMATEXTENSIBLE MakeWfx(uint32_t rate, DevFmt fmt, uint32_t channels) {
    WAVEFORMATEXTENSIBLE w = {};
    const uint32_t bytes = BytesPerSample(fmt);
    w.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    w.Format.nChannels = (WORD)channels;
    w.Format.nSamplesPerSec = rate;
    w.Format.wBitsPerSample = (WORD)(bytes * 8);
    w.Format.nBlockAlign = (WORD)(channels * bytes);
    w.Format.nAvgBytesPerSec = rate * w.Format.nBlockAlign;
    w.Format.cbSize = 22;
    w.Samples.wValidBitsPerSample = (WORD)ValidBits(fmt);
    DWORD mask = 0;
    if (channels == 1) mask = 0x4;              // FRONT_CENTER
    else if (channels == 2) mask = 0x3;         // FRONT_LEFT | FRONT_RIGHT
    else if (channels < 32) mask = (1u << channels) - 1;
    w.dwChannelMask = mask;
    w.SubFormat = (fmt == DevFmt::Float32) ? kSubFloat : kSubPcm;
    return w;
}

REFERENCE_TIME FramesToHns(uint32_t frames, uint32_t rate) {
    if (!rate) return 0;
    return (REFERENCE_TIME)(10000000.0 * (double)frames / (double)rate + 0.5);
}

std::wstring HrText(HRESULT hr) {
    switch (hr) {
    case S_OK: return L"OK";
    case AUDCLNT_E_DEVICE_IN_USE: return L"device is in use by another application";
    case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED:
        return L"exclusive mode is disabled for this device (Sound settings > Properties > Advanced)";
    case AUDCLNT_E_UNSUPPORTED_FORMAT: return L"format not supported by the device";
    case AUDCLNT_E_INVALID_DEVICE_PERIOD: return L"buffer size is below the minimum of the device";
    case AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED: return L"buffer size is not aligned";
    case AUDCLNT_E_DEVICE_INVALIDATED: return L"device was disconnected";
    case AUDCLNT_E_ENDPOINT_CREATE_FAILED: return L"cannot create endpoint";
    case E_ACCESSDENIED: return L"access denied (microphone privacy setting?)";
    }
    wchar_t buf[48];
    swprintf(buf, 48, L"error 0x%08lX", (unsigned long)hr);
    return buf;
}

static HRESULT ActivateClient(const std::wstring& id, IAudioClient** out) {
    IMMDeviceEnumerator* en = nullptr;
    HRESULT hr = CreateEnumerator(&en);
    if (FAILED(hr)) return hr;
    IMMDevice* dev = nullptr;
    hr = en->GetDevice(id.c_str(), &dev);
    en->Release();
    if (FAILED(hr)) return hr;
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)out);
    dev->Release();
    return hr;
}

bool IsFormatSupportedExclusive(const std::wstring& deviceId, const WAVEFORMATEXTENSIBLE& wfx) {
    IAudioClient* c = nullptr;
    if (FAILED(ActivateClient(deviceId, &c)) || !c) return false;
    HRESULT hr = c->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, (const WAVEFORMATEX*)&wfx, nullptr);
    c->Release();
    return hr == S_OK;
}

uint32_t MinPeriodFrames(const std::wstring& deviceId, uint32_t rate) {
    IAudioClient* c = nullptr;
    if (FAILED(ActivateClient(deviceId, &c)) || !c) return 0;
    REFERENCE_TIME def = 0, mn = 0;
    uint32_t frames = 0;
    if (SUCCEEDED(c->GetDevicePeriod(&def, &mn)) && mn > 0)
        frames = (uint32_t)((double)mn * rate / 10000000.0 + 0.999);
    c->Release();
    return frames;
}

ExclusiveProbe::~ExclusiveProbe() { SafeRelease(client_); }

bool ExclusiveProbe::Open(const std::wstring& deviceId) {
    SafeRelease(client_);
    return SUCCEEDED(ActivateClient(deviceId, &client_)) && client_;
}

bool ExclusiveProbe::Supports(uint32_t rate, DevFmt fmt, uint32_t channels) const {
    if (!client_) return false;
    WAVEFORMATEXTENSIBLE w = MakeWfx(rate, fmt, channels);
    return client_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, (const WAVEFORMATEX*)&w, nullptr) == S_OK;
}

bool ExclusiveProbe::SupportsAnyFormat(uint32_t rate, uint32_t channels) const {
    for (int f = 0; f < kDevFmtCount; ++f)
        if (Supports(rate, (DevFmt)f, channels)) return true;
    return false;
}

uint32_t ExclusiveProbe::MinFrames(uint32_t rate) const {
    if (!client_) return 0;
    REFERENCE_TIME def = 0, mn = 0;
    if (FAILED(client_->GetDevicePeriod(&def, &mn)) || mn <= 0) return 0;
    return (uint32_t)((double)mn * rate / 10000000.0 + 0.999);
}

HRESULT ExclusiveStream::Open(const std::wstring& deviceId, bool capture, const WAVEFORMATEXTENSIBLE& wfx,
                              uint32_t requestedFrames, HANDLE evt) {
    Close();
    rate = wfx.Format.nSamplesPerSec;
    blockAlign = wfx.Format.nBlockAlign;

    HRESULT hr = ActivateClient(deviceId, &client);
    if (FAILED(hr)) return hr;

    REFERENCE_TIME defP = 0, minP = 0;
    client->GetDevicePeriod(&defP, &minP);
    REFERENCE_TIME period = FramesToHns(requestedFrames, rate);
    if (minP > 0 && period < minP) period = minP;

    const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, flags, period, period, (const WAVEFORMATEX*)&wfx, nullptr);
    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        // Documented recovery: take the aligned size, recreate the client, initialise again.
        UINT32 aligned = 0;
        client->GetBufferSize(&aligned);
        SafeRelease(client);
        if (aligned == 0) return hr;
        hr = ActivateClient(deviceId, &client);
        if (FAILED(hr)) return hr;
        period = FramesToHns(aligned, rate);
        hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, flags, period, period, (const WAVEFORMATEX*)&wfx,
                                nullptr);
    }
    if (FAILED(hr)) {
        Close();
        return hr;
    }

    UINT32 bufFrames = 0;
    hr = client->GetBufferSize(&bufFrames);
    if (FAILED(hr)) {
        Close();
        return hr;
    }
    frames = bufFrames;
    client->GetStreamLatency(&streamLatencyHns);

    if (evt) {
        hr = client->SetEventHandle(evt);
        if (FAILED(hr)) {
            Close();
            return hr;
        }
    }
    hr = capture ? client->GetService(__uuidof(IAudioCaptureClient), (void**)&cap)
                 : client->GetService(__uuidof(IAudioRenderClient), (void**)&render);
    if (FAILED(hr)) {
        Close();
        return hr;
    }
    return S_OK;
}

void ExclusiveStream::Close() {
    if (client) client->Stop();
    SafeRelease(render);
    SafeRelease(cap);
    SafeRelease(client);
    frames = 0;
}

} // namespace fa

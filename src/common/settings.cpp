#include "settings.h"

#include "wasapi_common.h"

namespace fa {

static bool ReadDword(HKEY k, const wchar_t* name, DWORD& out) {
    DWORD type = 0, size = sizeof(DWORD), v = 0;
    if (RegQueryValueExW(k, name, nullptr, &type, (LPBYTE)&v, &size) == ERROR_SUCCESS && type == REG_DWORD) {
        out = v;
        return true;
    }
    return false;
}

static bool ReadString(HKEY k, const wchar_t* name, std::wstring& out) {
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(k, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != REG_SZ) return false;
    std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(k, name, nullptr, &type, (LPBYTE)&buf[0], &size) != ERROR_SUCCESS) return false;
    out = buf.c_str();
    return true;
}

static void WriteDword(HKEY k, const wchar_t* name, DWORD v) {
    RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
}
static void WriteString(HKEY k, const wchar_t* name, const std::wstring& s) {
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)s.c_str(), (DWORD)((s.size() + 1) * sizeof(wchar_t)));
}

void LoadSettings(Settings& s) {
    s = Settings();
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    DWORD v = 0;
    ReadString(k, L"InputDevice", s.inDevice);
    ReadString(k, L"OutputDevice", s.outDevice);
    if (ReadDword(k, L"InputEnabled", v)) s.inEnabled = v != 0;
    if (ReadDword(k, L"OutputEnabled", v)) s.outEnabled = v != 0;
    if (ReadDword(k, L"SampleRate", v)) s.sampleRate = ClampU(v, 8000, 384000);
    if (ReadDword(k, L"BufferFrames", v)) s.bufferFrames = ClampU(v, 16, 8192);
    if (ReadDword(k, L"InputFormat", v)) s.inFmt = (DevFmt)ClampU(v, 0, kDevFmtCount - 1);
    if (ReadDword(k, L"OutputFormat", v)) s.outFmt = (DevFmt)ClampU(v, 0, kDevFmtCount - 1);
    if (ReadDword(k, L"InputChannels", v)) s.inCh = ClampU(v, 1, kMaxChannels);
    if (ReadDword(k, L"OutputChannels", v)) s.outCh = ClampU(v, 1, kMaxChannels);
    if (ReadDword(k, L"InputSafety", v)) s.inputSafety = ClampU(v, 0, 4);
    if (ReadDword(k, L"LatencyOffset", v)) s.latencyOffset = ClampI((int32_t)v, -1024, 1024);
    if (ReadDword(k, L"ThreadMode", v)) s.threadMode = ClampU(v, 0, 1);
    if (ReadDword(k, L"InputTrimDb10", v)) s.inTrimDb10 = ClampI((int32_t)v, -240, 120);
    if (ReadDword(k, L"OutputTrimDb10", v)) s.outTrimDb10 = ClampI((int32_t)v, -240, 120);
    RegCloseKey(k);
}

bool SaveSettings(const Settings& s) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegKey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;
    WriteString(k, L"InputDevice", s.inDevice);
    WriteString(k, L"OutputDevice", s.outDevice);
    WriteDword(k, L"InputEnabled", s.inEnabled);
    WriteDword(k, L"OutputEnabled", s.outEnabled);
    WriteDword(k, L"SampleRate", s.sampleRate);
    WriteDword(k, L"BufferFrames", s.bufferFrames);
    WriteDword(k, L"InputFormat", (DWORD)s.inFmt);
    WriteDword(k, L"OutputFormat", (DWORD)s.outFmt);
    WriteDword(k, L"InputChannels", s.inCh);
    WriteDword(k, L"OutputChannels", s.outCh);
    WriteDword(k, L"InputSafety", s.inputSafety);
    WriteDword(k, L"LatencyOffset", (DWORD)s.latencyOffset);
    WriteDword(k, L"ThreadMode", s.threadMode);
    WriteDword(k, L"InputTrimDb10", (DWORD)s.inTrimDb10);
    WriteDword(k, L"OutputTrimDb10", (DWORD)s.outTrimDb10);
    RegCloseKey(k);
    return true;
}

void ResolveDefaultDevices(Settings& s) {
    if (s.inDevice.empty()) s.inDevice = PickDefaultDevice(true);
    if (s.outDevice.empty()) s.outDevice = PickDefaultDevice(false);
}

void NotifyDriverSettingsChanged() {
    HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, kChangedEventName);
    if (h) {
        SetEvent(h);
        CloseHandle(h);
    }
}

} // namespace fa

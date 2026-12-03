// settings.h — configuration shared by the driver DLL and the control panel.
// Stored per-user in HKCU\Software\FifineAmpliASIO. The panel writes, the driver reads.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>

#include <stdint.h>
#include <string>

#include "engine_core.h"

namespace fa {

// {7B3C2A51-9D4E-4F6B-8A12-5E0F3C91D7A4}
static const GUID CLSID_FifineAmpliAsio = {
    0x7b3c2a51, 0x9d4e, 0x4f6b, {0x8a, 0x12, 0x5e, 0x0f, 0x3c, 0x91, 0xd7, 0xa4}};

constexpr const wchar_t* kDriverName = L"Fifine Ampli 1 ASIO";
constexpr const char* kDriverNameA = "Fifine Ampli 1 ASIO";
constexpr const wchar_t* kPanelExe = L"FifineAmpliPanel.exe";
constexpr const wchar_t* kRegKey = L"Software\\FifineAmpliASIO";
constexpr const wchar_t* kStatsMapName = L"Local\\FifineAmpliASIO.Stats";
constexpr const wchar_t* kChangedEventName = L"Local\\FifineAmpliASIO.Changed";

constexpr int kMaxChannels = 8;

struct Settings {
    std::wstring inDevice;  // IMMDevice id; empty = auto (Ampli/Fifine, else default)
    std::wstring outDevice;
    bool inEnabled = true;
    bool outEnabled = true;
    uint32_t sampleRate = 48000;
    uint32_t bufferFrames = 256;
    DevFmt inFmt = DevFmt::Pcm16;   // safest default for cheap USB class-compliant cards
    DevFmt outFmt = DevFmt::Pcm16;
    uint32_t inCh = 2;
    uint32_t outCh = 2;
    uint32_t inputSafety = 0;       // extra blocks of input buffering (0..4): more stable, more latency
    int32_t latencyOffset = 0;      // frames added to the latency reported to the host (-1024..1024)
    uint32_t threadMode = 1;        // 0 = MMCSS "Pro Audio", 1 = MMCSS "Pro Audio" + critical priority
    int32_t inTrimDb10 = 0;         // digital input trim, tenths of dB (-240..+120)
    int32_t outTrimDb10 = 0;        // digital output trim
};

// Live status exported by the running driver (named shared memory), read by the panel.
struct SharedStats {
    uint32_t magic;       // 'FASt'
    uint32_t version;
    volatile LONG running;
    volatile LONG hostPid;
    uint32_t sampleRate;
    uint32_t frames;
    uint32_t inCh;
    uint32_t outCh;
    volatile LONG xruns;
    volatile LONG cpuPermille;   // callback time / period * 1000
    volatile LONG inLatencyFrames;
    volatile LONG outLatencyFrames;
    volatile LONG peakIn[kMaxChannels];   // Q15 peaks since last read
    volatile LONG peakOut[kMaxChannels];
};
constexpr uint32_t kStatsMagic = 0x74534146; // 'FAST'
constexpr uint32_t kStatsVersion = 1;

// --- registry helpers ---------------------------------------------------------
void LoadSettings(Settings& s);
bool SaveSettings(const Settings& s);
// Fills empty device ids with the best guess (Ampli/Fifine, else the default endpoint).
void ResolveDefaultDevices(Settings& s);
// Wakes a running driver so it asks the host to reset the audio engine.
void NotifyDriverSettingsChanged();

inline uint32_t ClampU(uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline int32_t ClampI(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }

} // namespace fa

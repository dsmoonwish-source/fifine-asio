// asio_min.h — minimal, clean-room declaration of the ASIO driver interface.
//
// ASIO is a trademark and software of Steinberg Media Technologies GmbH.
// This header only describes the binary interface (vtable order + struct
// layout) that ASIO hosts such as FL Studio expect from a driver. It contains
// no code from the Steinberg SDK. If you prefer, replace it with the official
// SDK headers (asio.h / iasiodrv.h) — the driver code only uses these names.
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

namespace fa {
namespace asio {

typedef int32_t Long;
typedef Long Bool;
typedef Long Error;
typedef Long SampleType;

constexpr Bool kTrue = 1;
constexpr Bool kFalse = 0;

constexpr Error ASE_OK = 0;
constexpr Error ASE_SUCCESS = 0x3f4847a0;
constexpr Error ASE_NotPresent = -1000;
constexpr Error ASE_HWMalfunction = -999;
constexpr Error ASE_InvalidParameter = -998;
constexpr Error ASE_InvalidMode = -997;
constexpr Error ASE_SPNotAdvancing = -996;
constexpr Error ASE_NoClock = -995;
constexpr Error ASE_NoMemory = -994;

constexpr SampleType kSampleInt32LSB = 18;

// asioMessage selectors
constexpr Long kSelectorSupported = 1;
constexpr Long kEngineVersion = 2;
constexpr Long kResetRequest = 3;
constexpr Long kBufferSizeChange = 4;
constexpr Long kResyncRequest = 5;
constexpr Long kLatenciesChanged = 6;
constexpr Long kSupportsTimeInfo = 7;
constexpr Long kSupportsTimeCode = 8;
constexpr Long kOverload = 15;

#pragma pack(push, 4)

struct Samples {
    uint32_t hi;
    uint32_t lo;
};
struct TimeStamp {
    uint32_t hi;
    uint32_t lo;
};

struct ClockSource {
    Long index;
    Long associatedChannel;
    Long associatedGroup;
    Bool isCurrentSource;
    char name[32];
};

struct ChannelInfo {
    Long channel;
    Bool isInput;
    Bool isActive;
    Long channelGroup;
    SampleType type;
    char name[32];
};

struct BufferInfo {
    Bool isInput;
    Long channelNum;
    void* buffers[2];
};

struct Callbacks {
    void (*bufferSwitch)(Long doubleBufferIndex, Bool directProcess);
    void (*sampleRateDidChange)(double sRate);
    Long (*asioMessage)(Long selector, Long value, void* message, double* opt);
    void* (*bufferSwitchTimeInfo)(void* params, Long doubleBufferIndex, Bool directProcess);
};

#pragma pack(pop)

// Vtable order is part of the ABI — do not reorder.
// The host creates the driver with CoCreateInstance(clsid, NULL, INPROC, clsid, &iasio):
// the interface IID equals the driver CLSID, so QueryInterface must accept it.
struct IASIO : public IUnknown {
    virtual Bool init(void* sysHandle) = 0;
    virtual void getDriverName(char* name) = 0;
    virtual Long getDriverVersion() = 0;
    virtual void getErrorMessage(char* string) = 0;
    virtual Error start() = 0;
    virtual Error stop() = 0;
    virtual Error getChannels(Long* numInputChannels, Long* numOutputChannels) = 0;
    virtual Error getLatencies(Long* inputLatency, Long* outputLatency) = 0;
    virtual Error getBufferSize(Long* minSize, Long* maxSize, Long* preferredSize, Long* granularity) = 0;
    virtual Error canSampleRate(double sampleRate) = 0;
    virtual Error getSampleRate(double* sampleRate) = 0;
    virtual Error setSampleRate(double sampleRate) = 0;
    virtual Error getClockSources(ClockSource* clocks, Long* numSources) = 0;
    virtual Error setClockSource(Long reference) = 0;
    virtual Error getSamplePosition(Samples* sPos, TimeStamp* tStamp) = 0;
    virtual Error getChannelInfo(ChannelInfo* info) = 0;
    virtual Error createBuffers(BufferInfo* bufferInfos, Long numChannels, Long bufferSize, Callbacks* callbacks) = 0;
    virtual Error disposeBuffers() = 0;
    virtual Error controlPanel() = 0;
    virtual Error future(Long selector, void* opt) = 0;
    virtual Error outputReady() = 0;
};

} // namespace asio
} // namespace fa

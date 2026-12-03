// engine.h — the real-time core of the driver.
// One thread owns every WASAPI object (capture + render, both exclusive, event-driven)
// and calls the ASIO host's bufferSwitch() once per period.
#pragma once
#include "../common/asio_min.h"
#include "../common/wasapi_common.h"

#include <atomic>

namespace fa {

class Engine {
public:
    struct Params {
        Settings s;
        uint32_t rate = 48000;
        uint32_t frames = 256;
    };

    Engine() = default;
    ~Engine() { Dispose(); }
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Opens the devices and allocates the ASIO buffers. Host thread.
    // `fatalEvent` is signalled (from the engine thread) when the device disappears.
    HRESULT Create(const Params& p, asio::BufferInfo* infos, int32_t numInfos, asio::Callbacks* cb,
                   HANDLE fatalEvent, std::wstring& errorText);
    HRESULT Start();
    void Stop();
    void Dispose();

    bool IsCreated() const { return thread_ != nullptr; }
    bool IsRunning() const { return running_.load(); }
    bool InputActive(uint32_t ch) const { return ch < kMaxChannels && inActive_[ch]; }
    bool OutputActive(uint32_t ch) const { return ch < kMaxChannels && outActive_[ch]; }
    void GetPosition(asio::Samples* s, asio::TimeStamp* t) const;
    // Real latencies (frames) measured after the streams are open.
    int32_t InputLatencyFrames() const { return inLat_.load(); }
    int32_t OutputLatencyFrames() const { return outLat_.load(); }

private:
    static DWORD WINAPI ThreadEntry(LPVOID p) { return ((Engine*)p)->Run(); }
    DWORD Run();
    HRESULT OpenStreams(std::wstring& err);
    void Streaming();
    bool DrainCapture();
    void Process(uint8_t* renderDst);
    void FreeBuffers();
    static int64_t NowNs();

    Params p_;
    asio::Callbacks* cb_ = nullptr;
    HANDLE fatalEvent_ = nullptr;
    uint32_t N_ = 0;

    ExclusiveStream render_, capture_;
    bool useIn_ = false, useOut_ = false;

    HANDLE thread_ = nullptr;
    HANDLE startEvt_ = nullptr, stopEvt_ = nullptr, quitEvt_ = nullptr;
    HANDLE openedEvt_ = nullptr, stoppedEvt_ = nullptr;
    HANDLE capEvt_ = nullptr, rndEvt_ = nullptr;
    HRESULT openResult_ = E_FAIL;
    std::wstring openError_;

    std::atomic<bool> running_{false};
    std::atomic<int64_t> posSamples_{0};
    std::atomic<int64_t> posTimeNs_{0};
    std::atomic<int32_t> inLat_{0}, outLat_{0};

    // ASIO buffers: [channel][half]
    int32_t* bufIn_[kMaxChannels][2] = {};
    int32_t* bufOut_[kMaxChannels][2] = {};
    bool inActive_[kMaxChannels] = {};
    bool outActive_[kMaxChannels] = {};
    uint32_t bufIdx_ = 0;
    int64_t samplePos_ = 0;

    FrameFifo ring_;
    std::vector<int32_t> tmpIn_, tmpOut_, scratch_, capTmp_;
    int32_t inGain_ = 65536, outGain_ = 65536;

    SharedStats* stats_ = nullptr;
    HANDLE statsMap_ = nullptr;
    LARGE_INTEGER qpcFreq_{};
    int64_t cpuAvg_ = 0;
    int warm_ = 0; // blocks after start during which under/overruns are not counted (clocks settling)
};

} // namespace fa

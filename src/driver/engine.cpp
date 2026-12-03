#include "engine.h"

#include <avrt.h>
#include <malloc.h>

namespace fa {

int64_t Engine::NowNs() {
    static LARGE_INTEGER f = [] {
        LARGE_INTEGER x;
        QueryPerformanceFrequency(&x);
        return x;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (c.QuadPart / f.QuadPart) * 1000000000LL + (c.QuadPart % f.QuadPart) * 1000000000LL / f.QuadPart;
}

void Engine::GetPosition(asio::Samples* s, asio::TimeStamp* t) const {
    int64_t p = posSamples_.load(), n = posTimeNs_.load();
    if (s) {
        s->hi = (uint32_t)((uint64_t)p >> 32);
        s->lo = (uint32_t)((uint64_t)p & 0xFFFFFFFFu);
    }
    if (t) {
        t->hi = (uint32_t)((uint64_t)n >> 32);
        t->lo = (uint32_t)((uint64_t)n & 0xFFFFFFFFu);
    }
}

// ------------------------------------------------------------------------------------------------
HRESULT Engine::Create(const Params& p, asio::BufferInfo* infos, int32_t numInfos, asio::Callbacks* cb,
                       HANDLE fatalEvent, std::wstring& errorText) {
    Dispose();
    p_ = p;
    cb_ = cb;
    fatalEvent_ = fatalEvent;
    N_ = p.frames;
    useIn_ = p.s.inEnabled;
    useOut_ = p.s.outEnabled;
    QueryPerformanceFrequency(&qpcFreq_);

    // Which channels does the host want?
    for (int32_t i = 0; i < numInfos; ++i) {
        const auto& bi = infos[i];
        if (bi.channelNum < 0 || bi.channelNum >= (asio::Long)kMaxChannels) return E_INVALIDARG;
        if (bi.isInput) {
            if (!useIn_ || (uint32_t)bi.channelNum >= p.s.inCh) return E_INVALIDARG;
            inActive_[bi.channelNum] = true;
        } else {
            if (!useOut_ || (uint32_t)bi.channelNum >= p.s.outCh) return E_INVALIDARG;
            outActive_[bi.channelNum] = true;
        }
    }

    // Allocate (zeroed, 64-byte aligned) double buffers and hand the pointers to the host.
    const size_t bytes = (size_t)N_ * sizeof(int32_t);
    for (int32_t i = 0; i < numInfos; ++i) {
        auto& bi = infos[i];
        int32_t* (*arr)[2] = bi.isInput ? bufIn_ : bufOut_;
        for (int h = 0; h < 2; ++h) {
            if (!arr[bi.channelNum][h]) {
                arr[bi.channelNum][h] = (int32_t*)_aligned_malloc(bytes, 64);
                if (!arr[bi.channelNum][h]) {
                    FreeBuffers();
                    return E_OUTOFMEMORY;
                }
                memset(arr[bi.channelNum][h], 0, bytes);
            }
            bi.buffers[h] = arr[bi.channelNum][h];
        }
    }

    tmpIn_.assign((size_t)N_ * std::max<uint32_t>(p.s.inCh, 1), 0);
    tmpOut_.assign((size_t)N_ * std::max<uint32_t>(p.s.outCh, 1), 0);
    scratch_.assign(N_, 0);
    capTmp_.assign((size_t)N_ * 4 * std::max<uint32_t>(p.s.inCh, 1), 0);
    ring_.Init(std::max<uint32_t>(p.s.inCh, 1), N_ * (6 + p.s.inputSafety));
    inGain_ = GainQ16FromDb10(p.s.inTrimDb10);
    outGain_ = GainQ16FromDb10(p.s.outTrimDb10);

    // Shared status block for the control panel.
    statsMap_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedStats), kStatsMapName);
    if (statsMap_) {
        stats_ = (SharedStats*)MapViewOfFile(statsMap_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedStats));
        if (stats_) {
            memset((void*)stats_, 0, sizeof(SharedStats));
            stats_->magic = kStatsMagic;
            stats_->version = kStatsVersion;
            stats_->sampleRate = p.rate;
            stats_->frames = N_;
            stats_->inCh = useIn_ ? p.s.inCh : 0;
            stats_->outCh = useOut_ ? p.s.outCh : 0;
            stats_->hostPid = (LONG)GetCurrentProcessId();
        }
    }

    startEvt_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    stopEvt_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // manual-reset: seen by the streaming loop
    quitEvt_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    openedEvt_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    stoppedEvt_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    capEvt_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    rndEvt_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!startEvt_ || !stopEvt_ || !quitEvt_ || !openedEvt_ || !stoppedEvt_ || !capEvt_ || !rndEvt_) {
        Dispose();
        return E_FAIL;
    }

    thread_ = CreateThread(nullptr, 0, ThreadEntry, this, 0, nullptr);
    if (!thread_) {
        Dispose();
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (WaitForSingleObject(openedEvt_, 10000) != WAIT_OBJECT_0) {
        errorText = L"Timed out while opening the audio devices.";
        Dispose();
        return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    }
    if (FAILED(openResult_)) {
        HRESULT hr = openResult_;
        errorText = openError_;
        Dispose();
        return hr;
    }
    return S_OK;
}

HRESULT Engine::Start() {
    if (!thread_) return E_FAIL;
    if (running_.load()) return S_OK;
    ResetEvent(stopEvt_);
    ResetEvent(stoppedEvt_);
    running_ = true;
    if (stats_) {
        InterlockedExchange(&stats_->xruns, 0);
        InterlockedExchange(&stats_->running, 1);
    }
    SetEvent(startEvt_);
    return S_OK;
}

void Engine::Stop() {
    if (!thread_ || !running_.load()) return;
    SetEvent(stopEvt_);
    WaitForSingleObject(stoppedEvt_, 5000);
    running_ = false;
    if (stats_) InterlockedExchange(&stats_->running, 0);
}

void Engine::Dispose() {
    if (thread_) {
        Stop();
        SetEvent(quitEvt_);
        if (WaitForSingleObject(thread_, 5000) == WAIT_TIMEOUT) TerminateThread(thread_, 0);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    HANDLE* hs[] = {&startEvt_, &stopEvt_, &quitEvt_, &openedEvt_, &stoppedEvt_, &capEvt_, &rndEvt_};
    for (auto h : hs)
        if (*h) {
            CloseHandle(*h);
            *h = nullptr;
        }
    render_.Close();
    capture_.Close();
    if (stats_) {
        InterlockedExchange(&stats_->running, 0);
        UnmapViewOfFile((void*)stats_);
        stats_ = nullptr;
    }
    if (statsMap_) {
        CloseHandle(statsMap_);
        statsMap_ = nullptr;
    }
    FreeBuffers();
    memset(inActive_, 0, sizeof(inActive_));
    memset(outActive_, 0, sizeof(outActive_));
    running_ = false;
    cb_ = nullptr;
}

void Engine::FreeBuffers() {
    for (uint32_t c = 0; c < kMaxChannels; ++c)
        for (int h = 0; h < 2; ++h) {
            if (bufIn_[c][h]) _aligned_free(bufIn_[c][h]);
            if (bufOut_[c][h]) _aligned_free(bufOut_[c][h]);
            bufIn_[c][h] = bufOut_[c][h] = nullptr;
        }
}

// ------------------------------------------------------------------------------------------------
HRESULT Engine::OpenStreams(std::wstring& err) {
    if (useOut_) {
        auto w = MakeWfx(p_.rate, p_.s.outFmt, p_.s.outCh);
        HRESULT hr = render_.Open(p_.s.outDevice, false, w, N_, rndEvt_);
        if (FAILED(hr)) {
            err = L"Output: " + HrText(hr);
            return hr;
        }
        if (render_.frames != N_) {
            err = L"Output device uses a different period than requested.";
            return E_FAIL;
        }
    }
    if (useIn_) {
        auto w = MakeWfx(p_.rate, p_.s.inFmt, p_.s.inCh);
        HRESULT hr = capture_.Open(p_.s.inDevice, true, w, N_, capEvt_);
        if (FAILED(hr)) {
            err = L"Input: " + HrText(hr);
            return hr;
        }
        if (capture_.frames != N_) {
            err = L"Input device uses a different period than requested.";
            return E_FAIL;
        }
    }
    const double rate = (double)p_.rate;
    auto hnsToFrames = [&](REFERENCE_TIME h) { return (int32_t)((double)h * rate / 1e7 + 0.5); };
    const int32_t n = (int32_t)N_;
    int32_t inL = std::max(n, useIn_ ? hnsToFrames(capture_.streamLatencyHns) : 0) + (int32_t)(N_ * p_.s.inputSafety);
    int32_t outL = std::max(n, useOut_ ? hnsToFrames(render_.streamLatencyHns) : 0);
    inLat_ = std::max(0, inL + p_.s.latencyOffset);
    outLat_ = std::max(0, outL + p_.s.latencyOffset);
    if (stats_) {
        InterlockedExchange(&stats_->inLatencyFrames, inLat_.load());
        InterlockedExchange(&stats_->outLatencyFrames, outLat_.load());
    }
    return S_OK;
}

DWORD Engine::Run() {
    ComInit com;
    DWORD taskIdx = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);
    if (mm) {
        if (p_.s.threadMode == 1) AvSetMmThreadPriority(mm, AVRT_PRIORITY_CRITICAL);
    } else {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    }

    openResult_ = OpenStreams(openError_);
    SetEvent(openedEvt_);
    if (FAILED(openResult_)) {
        render_.Close();
        capture_.Close();
        if (mm) AvRevertMmThreadCharacteristics(mm);
        return 0;
    }

    HANDLE waits[2] = {startEvt_, quitEvt_};
    for (;;) {
        DWORD r = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (r != WAIT_OBJECT_0) break;
        Streaming();
        SetEvent(stoppedEvt_);
    }
    render_.Close();
    capture_.Close();
    if (mm) AvRevertMmThreadCharacteristics(mm);
    return 0;
}

bool Engine::DrainCapture() {
    if (!useIn_ || !capture_.cap) return true;
    for (;;) {
        UINT32 pk = 0;
        HRESULT hr = capture_.cap->GetNextPacketSize(&pk);
        if (FAILED(hr)) return false;
        if (pk == 0) break;
        BYTE* data = nullptr;
        UINT32 nf = 0;
        DWORD fl = 0;
        hr = capture_.cap->GetBuffer(&data, &nf, &fl, nullptr, nullptr);
        if (FAILED(hr)) return false;
        const uint32_t samples = nf * p_.s.inCh;
        if (samples > capTmp_.size()) capTmp_.resize(samples); // rare: oversized packet
        if (fl & AUDCLNT_BUFFERFLAGS_SILENT) std::fill(capTmp_.begin(), capTmp_.begin() + samples, 0);
        else DeviceToInt32(data, p_.s.inFmt, samples, capTmp_.data());
        capture_.cap->ReleaseBuffer(nf);
        if ((fl & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) && warm_ <= 0)
            if (stats_) InterlockedIncrement(&stats_->xruns);
        if (ring_.Push(capTmp_.data(), nf) > 0 && warm_ <= 0)
            if (stats_) InterlockedIncrement(&stats_->xruns);
    }
    return true;
}

void Engine::Streaming() {
    const uint32_t N = N_;
    ring_.Clear();
    if (useIn_) ring_.PushSilence(p_.s.inputSafety * N);
    bufIdx_ = 0;
    samplePos_ = 0;
    posSamples_ = 0;
    cpuAvg_ = 0;
    warm_ = 16;
    for (uint32_t c = 0; c < kMaxChannels; ++c)
        for (int h = 0; h < 2; ++h) {
            if (bufIn_[c][h]) memset(bufIn_[c][h], 0, N * sizeof(int32_t));
            if (bufOut_[c][h]) memset(bufOut_[c][h], 0, N * sizeof(int32_t));
        }

    // Prime the render buffer with silence so the first event has something to play.
    if (useOut_) {
        BYTE* d = nullptr;
        if (SUCCEEDED(render_.render->GetBuffer(N, &d)) && d) render_.render->ReleaseBuffer(N, AUDCLNT_BUFFERFLAGS_SILENT);
    }
    if (useIn_) capture_.Start();
    if (useOut_) render_.Start();

    // Wait list: stop, [capture], [render]
    HANDLE h[3];
    int role[3]; // 0 stop, 1 capture, 2 render
    int n = 0;
    h[n] = stopEvt_; role[n++] = 0;
    if (useIn_) { h[n] = capEvt_; role[n++] = 1; }
    if (useOut_) { h[n] = rndEvt_; role[n++] = 2; }

    const DWORD periodMs = std::max<DWORD>(1, (DWORD)((double)N * 1000.0 / p_.rate));
    bool fatal = false;

    for (;;) {
        DWORD r = WaitForMultipleObjects((DWORD)n, h, FALSE, 2000);
        if (r == WAIT_TIMEOUT) { // device stalled
            if (stats_) InterlockedIncrement(&stats_->xruns);
            continue;
        }
        if (r < WAIT_OBJECT_0 || r >= WAIT_OBJECT_0 + (DWORD)n) break;
        const int which = role[r - WAIT_OBJECT_0];
        if (which == 0) break;

        if (which == 1) {
            if (!DrainCapture()) { fatal = true; break; }
            if (!useOut_) { // input-only: the capture clock drives the host
                while (ring_.Frames() >= N) Process(nullptr);
            }
        } else {
            if (useIn_) {
                if (!DrainCapture()) { fatal = true; break; }
                if (ring_.Frames() < N) { // capture event has not fired yet: give it a moment
                    WaitForSingleObject(capEvt_, std::max<DWORD>(1, periodMs / 2));
                    if (!DrainCapture()) { fatal = true; break; }
                }
            }
            BYTE* d = nullptr;
            HRESULT hr = render_.render->GetBuffer(N, &d);
            if (FAILED(hr) || !d) { fatal = true; break; }
            Process(d);
            render_.render->ReleaseBuffer(N, 0);
        }
    }

    if (useOut_) { render_.Stop(); render_.Reset(); }
    if (useIn_) { capture_.Stop(); capture_.Reset(); }
    if (fatal && fatalEvent_) SetEvent(fatalEvent_);
}

void Engine::Process(uint8_t* renderDst) {
    const uint32_t N = N_;
    const uint32_t idx = bufIdx_;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);

    // ---- inputs -----------------------------------------------------------------------------
    if (useIn_) {
        uint32_t got = ring_.Pop(tmpIn_.data(), N);
        if (got < N) {
            std::fill(tmpIn_.begin() + (size_t)got * p_.s.inCh, tmpIn_.begin() + (size_t)N * p_.s.inCh, 0);
            if (stats_ && warm_ <= 0) InterlockedIncrement(&stats_->xruns);
        }
        for (uint32_t c = 0; c < p_.s.inCh && c < kMaxChannels; ++c) {
            if (!inActive_[c]) continue;
            int32_t* dst = bufIn_[c][idx];
            Deinterleave(tmpIn_.data(), p_.s.inCh, c, N, dst);
            ApplyGainQ16(dst, N, inGain_);
            if (stats_) {
                LONG pk = PeakQ15(dst, N);
                if (pk > stats_->peakIn[c]) stats_->peakIn[c] = pk;
            }
        }
    }

    posSamples_ = samplePos_;
    posTimeNs_ = NowNs();

    // ---- host callback ------------------------------------------------------------------------
    if (cb_ && cb_->bufferSwitch) cb_->bufferSwitch((asio::Long)idx, asio::kTrue);

    // ---- outputs ------------------------------------------------------------------------------
    if (useOut_ && renderDst) {
        std::fill(tmpOut_.begin(), tmpOut_.begin() + (size_t)N * p_.s.outCh, 0);
        for (uint32_t c = 0; c < p_.s.outCh && c < kMaxChannels; ++c) {
            if (!outActive_[c]) continue;
            memcpy(scratch_.data(), bufOut_[c][idx], N * sizeof(int32_t)); // never modify host memory
            ApplyGainQ16(scratch_.data(), N, outGain_);
            if (stats_) {
                LONG pk = PeakQ15(scratch_.data(), N);
                if (pk > stats_->peakOut[c]) stats_->peakOut[c] = pk;
            }
            InterleaveInto(scratch_.data(), p_.s.outCh, c, N, tmpOut_.data());
        }
        Int32ToDevice(tmpOut_.data(), p_.s.outFmt, N * p_.s.outCh, renderDst);
    }

    samplePos_ += N;
    bufIdx_ ^= 1;
    if (warm_ > 0) --warm_;

    QueryPerformanceCounter(&t1);
    if (stats_) {
        // cpu permille = callback duration / period, lightly smoothed
        int64_t us = (t1.QuadPart - t0.QuadPart) * 1000000LL / qpcFreq_.QuadPart;
        int64_t periodUs = (int64_t)N * 1000000LL / p_.rate;
        int64_t pm = periodUs ? us * 1000 / periodUs : 0;
        cpuAvg_ = (cpuAvg_ * 7 + pm) / 8;
        InterlockedExchange(&stats_->cpuPermille, (LONG)cpuAvg_);
    }
}

} // namespace fa

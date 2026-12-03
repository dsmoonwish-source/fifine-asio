// engine_core.h — platform-independent audio helpers (no Windows headers).
// Shared by the driver and the panel and unit-tested on any OS.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fa {

// Sample layout on the WASAPI (device) side. ASIO side is always Int32LSB.
enum class DevFmt : uint32_t {
    Pcm16 = 0,     // 16-bit PCM
    Pcm24 = 1,     // 24-bit PCM, packed 3 bytes
    Pcm24in32 = 2, // 24-bit PCM, left-justified in a 32-bit container
    Pcm32 = 3,     // 32-bit PCM
    Float32 = 4,   // 32-bit IEEE float
};
constexpr int kDevFmtCount = 5;

inline uint32_t BytesPerSample(DevFmt f) {
    switch (f) {
    case DevFmt::Pcm16: return 2;
    case DevFmt::Pcm24: return 3;
    default: return 4;
    }
}
inline uint32_t ValidBits(DevFmt f) {
    switch (f) {
    case DevFmt::Pcm16: return 16;
    case DevFmt::Pcm24: return 24;
    case DevFmt::Pcm24in32: return 24;
    default: return 32;
    }
}
inline const wchar_t* FmtName(DevFmt f) {
    switch (f) {
    case DevFmt::Pcm16: return L"16-bit";
    case DevFmt::Pcm24: return L"24-bit";
    case DevFmt::Pcm24in32: return L"24-bit (32 container)";
    case DevFmt::Pcm32: return L"32-bit";
    case DevFmt::Float32: return L"32-bit float";
    }
    return L"?";
}

inline int32_t ClampToInt32(int64_t v) {
    if (v > INT32_MAX) return INT32_MAX;
    if (v < INT32_MIN) return INT32_MIN;
    return (int32_t)v;
}

// ---- device bytes -> interleaved Int32LSB (full-scale left-justified) -------
inline void DeviceToInt32(const uint8_t* src, DevFmt f, uint32_t samples, int32_t* dst) {
    switch (f) {
    case DevFmt::Pcm16:
        for (uint32_t i = 0; i < samples; ++i) {
            int16_t v;
            std::memcpy(&v, src + i * 2, 2);
            dst[i] = (int32_t)((uint32_t)(uint16_t)v << 16);
        }
        break;
    case DevFmt::Pcm24:
        for (uint32_t i = 0; i < samples; ++i) {
            const uint8_t* p = src + i * 3;
            dst[i] = (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24));
        }
        break;
    case DevFmt::Pcm24in32:
        for (uint32_t i = 0; i < samples; ++i) {
            int32_t v;
            std::memcpy(&v, src + i * 4, 4);
            dst[i] = (int32_t)((uint32_t)v & 0xFFFFFF00u);
        }
        break;
    case DevFmt::Pcm32:
        std::memcpy(dst, src, (size_t)samples * 4);
        break;
    case DevFmt::Float32:
        for (uint32_t i = 0; i < samples; ++i) {
            float v;
            std::memcpy(&v, src + i * 4, 4);
            if (!(v == v)) v = 0.0f; // NaN
            double d = (double)v * 2147483648.0;
            if (d >= 2147483647.0) dst[i] = INT32_MAX;
            else if (d <= -2147483648.0) dst[i] = INT32_MIN;
            else dst[i] = (int32_t)std::lrint(d);
        }
        break;
    }
}

// ---- interleaved Int32LSB -> device bytes -----------------------------------
inline void Int32ToDevice(const int32_t* src, DevFmt f, uint32_t samples, uint8_t* dst) {
    switch (f) {
    case DevFmt::Pcm16:
        for (uint32_t i = 0; i < samples; ++i) {
            int64_t t = ((int64_t)src[i] + 0x8000) >> 16;
            if (t > 32767) t = 32767;
            int16_t v = (int16_t)t;
            std::memcpy(dst + i * 2, &v, 2);
        }
        break;
    case DevFmt::Pcm24:
        for (uint32_t i = 0; i < samples; ++i) {
            int64_t t = ((int64_t)src[i] + 0x80) >> 8;
            if (t > 8388607) t = 8388607;
            uint32_t u = (uint32_t)t;
            dst[i * 3 + 0] = (uint8_t)(u);
            dst[i * 3 + 1] = (uint8_t)(u >> 8);
            dst[i * 3 + 2] = (uint8_t)(u >> 16);
        }
        break;
    case DevFmt::Pcm24in32:
        for (uint32_t i = 0; i < samples; ++i) {
            int64_t t = ((int64_t)src[i] + 0x80) & ~(int64_t)0xFF;
            int32_t v = ClampToInt32(t);
            v = (int32_t)((uint32_t)v & 0xFFFFFF00u);
            std::memcpy(dst + i * 4, &v, 4);
        }
        break;
    case DevFmt::Pcm32:
        std::memcpy(dst, src, (size_t)samples * 4);
        break;
    case DevFmt::Float32:
        for (uint32_t i = 0; i < samples; ++i) {
            float v = (float)((double)src[i] * (1.0 / 2147483648.0));
            std::memcpy(dst + i * 4, &v, 4);
        }
        break;
    }
}

// ---- planar <-> interleaved --------------------------------------------------
// Copy channel `ch` out of interleaved frames (stride = devCh) into a planar buffer.
inline void Deinterleave(const int32_t* inter, uint32_t devCh, uint32_t ch, uint32_t frames, int32_t* planar) {
    for (uint32_t i = 0; i < frames; ++i) planar[i] = inter[(size_t)i * devCh + ch];
}
// Write a planar buffer into channel `ch` of interleaved frames.
inline void InterleaveInto(const int32_t* planar, uint32_t devCh, uint32_t ch, uint32_t frames, int32_t* inter) {
    for (uint32_t i = 0; i < frames; ++i) inter[(size_t)i * devCh + ch] = planar[i];
}

// ---- gain / peak -------------------------------------------------------------
// Trim is stored in tenths of a dB. Returns Q16 linear gain (65536 == unity).
inline int32_t GainQ16FromDb10(int db10) {
    double lin = std::pow(10.0, (double)db10 / 200.0);
    double q = lin * 65536.0 + 0.5;
    if (q > 2147483647.0) q = 2147483647.0;
    return (int32_t)q;
}
inline void ApplyGainQ16(int32_t* buf, uint32_t n, int32_t q16) {
    if (q16 == 65536) return;
    for (uint32_t i = 0; i < n; ++i) buf[i] = ClampToInt32(((int64_t)buf[i] * q16) >> 16);
}
// Peak as 0..32767 (Q15 of full scale).
inline int32_t PeakQ15(const int32_t* buf, uint32_t n) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i) {
        int64_t v = buf[i];
        uint32_t a = (uint32_t)(v < 0 ? -v : v > INT32_MAX ? INT32_MAX : v);
        if (a > m) m = a;
    }
    uint32_t q = m >> 16;
    return (int32_t)(q > 32767u ? 32767u : q);
}

// ---- single-thread FIFO of interleaved frames -------------------------------
// Used by the engine to bridge the capture packets into render-sized blocks.
// Not thread-safe by design: the engine drives everything from one thread.
class FrameFifo {
public:
    void Init(uint32_t channels, uint32_t capacityFrames) {
        ch_ = channels ? channels : 1;
        cap_ = capacityFrames ? capacityFrames : 1;
        buf_.assign((size_t)ch_ * cap_, 0);
        head_ = count_ = 0;
    }
    void Clear() { head_ = count_ = 0; }
    uint32_t Frames() const { return count_; }
    uint32_t Capacity() const { return cap_; }
    uint32_t Channels() const { return ch_; }

    // Returns number of OLD frames dropped to make room (overrun).
    uint32_t Push(const int32_t* src, uint32_t frames) {
        uint32_t dropped = 0;
        if (frames > cap_) { // keep only the newest `cap_` frames
            src += (size_t)(frames - cap_) * ch_;
            dropped += frames - cap_;
            frames = cap_;
        }
        if (count_ + frames > cap_) {
            uint32_t over = count_ + frames - cap_;
            head_ = (head_ + over) % cap_;
            count_ -= over;
            dropped += over;
        }
        uint32_t tail = (head_ + count_) % cap_;
        uint32_t first = std::min(frames, cap_ - tail);
        std::memcpy(&buf_[(size_t)tail * ch_], src, (size_t)first * ch_ * 4);
        if (frames > first) std::memcpy(&buf_[0], src + (size_t)first * ch_, (size_t)(frames - first) * ch_ * 4);
        count_ += frames;
        return dropped;
    }
    void PushSilence(uint32_t frames) {
        std::vector<int32_t> z((size_t)frames * ch_, 0);
        Push(z.data(), frames);
    }
    // Pops up to `frames`; returns how many were really available. Caller zero-fills the rest.
    uint32_t Pop(int32_t* dst, uint32_t frames) {
        uint32_t n = std::min(frames, count_);
        uint32_t first = std::min(n, cap_ - head_);
        std::memcpy(dst, &buf_[(size_t)head_ * ch_], (size_t)first * ch_ * 4);
        if (n > first) std::memcpy(dst + (size_t)first * ch_, &buf_[0], (size_t)(n - first) * ch_ * 4);
        head_ = (head_ + n) % cap_;
        count_ -= n;
        return n;
    }

private:
    std::vector<int32_t> buf_;
    uint32_t ch_ = 1, cap_ = 1, head_ = 0, count_ = 0;
};

} // namespace fa

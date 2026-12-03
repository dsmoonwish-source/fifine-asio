// Unit tests for engine_core.h. Build: g++ -std=c++17 -I../src/common test_core.cpp
#include "engine_core.h"
#include <cstdio>
#include <cstdlib>

using namespace fa;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void TestRoundTrip(DevFmt f, int32_t tolerance) {
    const int32_t vals[] = {0, 1 << 16, -(1 << 16), 0x12345600, -0x12345600, 0x7FFF0000, -0x7FFF0000,
                            0x40000000, -0x40000000, INT32_MIN + 0x10000};
    const uint32_t n = sizeof(vals) / sizeof(vals[0]);
    std::vector<uint8_t> dev(n * 4 + 8, 0xCD);
    std::vector<int32_t> back(n);
    Int32ToDevice(vals, f, n, dev.data());
    DeviceToInt32(dev.data(), f, n, back.data());
    for (uint32_t i = 0; i < n; ++i) {
        int64_t d = (int64_t)back[i] - vals[i];
        if (d < 0) d = -d;
        if (d > tolerance) std::printf("  fmt %u idx %u: %d -> %d\n", (unsigned)f, i, vals[i], back[i]);
        CHECK(d <= tolerance);
    }
    // must not write past the end
    CHECK(dev[n * BytesPerSample(f)] == 0xCD);
}

static void TestSaturation() {
    int32_t max = INT32_MAX, min = INT32_MIN;
    uint8_t b[4];
    Int32ToDevice(&max, DevFmt::Pcm16, 1, b);
    int16_t v; std::memcpy(&v, b, 2); CHECK(v == 32767);
    Int32ToDevice(&min, DevFmt::Pcm16, 1, b);
    std::memcpy(&v, b, 2); CHECK(v == -32768);
    Int32ToDevice(&max, DevFmt::Pcm24, 1, b);
    CHECK(b[0] == 0xFF && b[1] == 0xFF && b[2] == 0x7F);
    Int32ToDevice(&min, DevFmt::Pcm24, 1, b);
    CHECK(b[0] == 0x00 && b[1] == 0x00 && b[2] == 0x80);
    int32_t o;
    Int32ToDevice(&max, DevFmt::Pcm24in32, 1, b);
    std::memcpy(&o, b, 4); CHECK(o == (int32_t)0x7FFFFF00);
    // float over-range input
    float big = 4.0f, nan = std::nanf("");
    int32_t r;
    DeviceToInt32((const uint8_t*)&big, DevFmt::Float32, 1, &r); CHECK(r == INT32_MAX);
    DeviceToInt32((const uint8_t*)&nan, DevFmt::Float32, 1, &r); CHECK(r == 0);
}

static void TestKnownValues() {
    // 16-bit 0x7FFF -> 0x7FFF0000, 0x8000 -> INT32_MIN
    uint8_t s16[4] = {0xFF, 0x7F, 0x00, 0x80};
    int32_t o[2];
    DeviceToInt32(s16, DevFmt::Pcm16, 2, o);
    CHECK(o[0] == 0x7FFF0000);
    CHECK(o[1] == INT32_MIN);
    // 24-bit packed 0x123456 -> 0x12345600 ; 0xFFFFFF -> -256
    uint8_t s24[6] = {0x56, 0x34, 0x12, 0xFF, 0xFF, 0xFF};
    DeviceToInt32(s24, DevFmt::Pcm24, 2, o);
    CHECK(o[0] == 0x12345600);
    CHECK(o[1] == -256);
}

static void TestFifo() {
    FrameFifo f;
    f.Init(2, 8);
    int32_t a[2 * 5], b[2 * 5];
    for (int i = 0; i < 10; ++i) a[i] = i;
    CHECK(f.Push(a, 5) == 0);
    CHECK(f.Frames() == 5);
    CHECK(f.Pop(b, 3) == 3);
    CHECK(b[0] == 0 && b[5] == 5);
    // 2 frames left ([3,4]); push 5 more -> 7 frames, wraps around the 8-frame ring
    CHECK(f.Push(a, 5) == 0);
    CHECK(f.Frames() == 7);
    CHECK(f.Push(a, 1) == 0);   // exactly full: [3,4,0,1,2,3,4,0]
    CHECK(f.Frames() == 8);
    // overflow by 2 drops the 2 oldest frames (3,4) -> [0,1,2,3,4,0,0,1]
    CHECK(f.Push(a, 2) == 2);
    CHECK(f.Frames() == 8);
    int32_t c[16];
    CHECK(f.Pop(c, 8) == 8);
    CHECK(c[0] == 0 && c[1] == 1);              // frame 0 of first re-push
    CHECK(c[2 * 6] == 0 && c[2 * 6 + 1] == 1);  // frame 6 = a[frame0]
    CHECK(c[2 * 7] == 2 && c[2 * 7 + 1] == 3);  // frame 7 = a[frame1]
    CHECK(f.Pop(c, 4) == 0);                 // empty
    // push larger than capacity keeps newest
    int32_t big[2 * 20];
    for (int i = 0; i < 40; ++i) big[i] = i;
    CHECK(f.Push(big, 20) == 12);
    CHECK(f.Frames() == 8);
    f.Pop(c, 8);
    CHECK(c[0] == 24); // frame 12 -> value 24
    f.Clear();
    CHECK(f.Frames() == 0);
    f.PushSilence(4);
    CHECK(f.Frames() == 4);
}

static void TestGainPeak() {
    CHECK(GainQ16FromDb10(0) == 65536);
    int32_t g6 = GainQ16FromDb10(60); // +6.0 dB ~ x1.995
    CHECK(g6 > 130000 && g6 < 131500);
    int32_t buf[3] = {INT32_MAX, 1 << 20, INT32_MIN};
    ApplyGainQ16(buf, 3, g6);
    CHECK(buf[0] == INT32_MAX);
    CHECK(buf[2] == INT32_MIN);
    int32_t m6 = GainQ16FromDb10(-60);
    int32_t h[1] = {1 << 30};
    ApplyGainQ16(h, 1, m6);
    CHECK(h[0] > (1 << 29) - (1 << 24) && h[0] < (1 << 29) + (1 << 24));
    int32_t p[4] = {0, -(1 << 30), 1 << 20, INT32_MIN};
    CHECK(PeakQ15(p, 4) == 32767);
    int32_t p2[2] = {0, 1 << 30};
    CHECK(PeakQ15(p2, 2) == 16384);
}

static void TestPlanar() {
    int32_t inter[6] = {1, 10, 2, 20, 3, 30};
    int32_t left[3], right[3];
    Deinterleave(inter, 2, 0, 3, left);
    Deinterleave(inter, 2, 1, 3, right);
    CHECK(left[0] == 1 && left[2] == 3 && right[1] == 20);
    int32_t out[6] = {0};
    InterleaveInto(left, 2, 0, 3, out);
    InterleaveInto(right, 2, 1, 3, out);
    CHECK(std::memcmp(out, inter, sizeof(out)) == 0);
}

int main() {
    TestRoundTrip(DevFmt::Pcm16, 1 << 15);
    TestRoundTrip(DevFmt::Pcm24, 1 << 7);
    TestRoundTrip(DevFmt::Pcm24in32, 1 << 7);
    TestRoundTrip(DevFmt::Pcm32, 0);
    TestRoundTrip(DevFmt::Float32, 128);
    TestSaturation();
    TestKnownValues();
    TestFifo();
    TestGainPeak();
    TestPlanar();
    if (g_fail) { std::printf("%d check(s) FAILED\n", g_fail); return 1; }
    std::printf("all tests passed\n");
    return 0;
}

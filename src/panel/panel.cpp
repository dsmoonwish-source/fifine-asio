// panel.cpp — control panel for the 11asio driver.
// Single window, custom-drawn with GDI+, dark and minimal. No external dependencies.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
using std::max;
using std::min;
#include <objidl.h>  // gdiplus.h needs it when WIN32_LEAN_AND_MEAN is set
#include <dwmapi.h>
#include <gdiplus.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "../common/wasapi_common.h"

using namespace Gdiplus;
using namespace fa;

// ---------------------------------------------------------------------------------------------
// Palette
// ---------------------------------------------------------------------------------------------
static const Color cBg(255, 15, 16, 19);
static const Color cCard(255, 23, 25, 30);
static const Color cLine(255, 40, 43, 51);
static const Color cField(255, 31, 34, 41);
static const Color cFieldHot(255, 41, 45, 54);
static const Color cText(255, 233, 235, 239);
static const Color cDim(255, 133, 139, 151);
static const Color cAccent(255, 122, 162, 255);
static const Color cOk(255, 91, 214, 160);
static const Color cBad(255, 255, 107, 107);

static const float kW = 880.f, kH = 656.f; // logical size

enum Type { T_Toggle, T_Drop, T_Seg, T_Slider, T_Step, T_Button };
enum Id {
    ID_INTOG, ID_OUTTOG, ID_INDEV, ID_OUTDEV, ID_RATE, ID_INFMT, ID_OUTFMT, ID_BUF,
    ID_SAFETY, ID_OFFSET, ID_INTRIM, ID_OUTTRIM, ID_INCH, ID_OUTCH, ID_PRIO,
    ID_RESET, ID_TEST, ID_CHECK, ID_APPLY, ID__COUNT
};

struct Ctl {
    Type type = T_Button;
    RectF r;
    bool enabled = true;
    std::vector<std::wstring> items;
    std::vector<char> itemOk;
    int sel = -1;
    int value = 0, minv = 0, maxv = 1, step = 1;
    bool on = false;
    bool primary = false;
    std::wstring label;
};

static const uint32_t kRates[6] = {44100, 48000, 88200, 96000, 176400, 192000};
static const wchar_t* kRateLabels[6] = {L"44.1", L"48", L"88.2", L"96", L"176.4", L"192"};
static const uint32_t kBufSteps[] = {32, 48, 64, 96, 128, 144, 192, 256, 384, 512, 768, 1024, 2048};

#define WM_TONE_DONE (WM_APP + 1)

// ---------------------------------------------------------------------------------------------
// Test tone (own thread, exclusive mode with the current UI settings)
// ---------------------------------------------------------------------------------------------
struct ToneJob {
    std::wstring device;
    uint32_t rate, frames, ch;
    DevFmt fmt;
    int32_t trimQ16;
    HWND notify;
    HANDLE stopEvt;
    HANDLE thread = nullptr;
};

static DWORD WINAPI ToneProc(LPVOID p) {
    ToneJob* j = (ToneJob*)p;
    ComInit com;
    HRESULT result = S_OK;
    HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    {
        ExclusiveStream st;
        HRESULT hr = st.Open(j->device, false, MakeWfx(j->rate, j->fmt, j->ch), j->frames, evt);
        if (FAILED(hr)) {
            result = hr;
        } else {
            const uint32_t N = st.frames;
            std::vector<int32_t> tmp((size_t)N * j->ch);
            double phase = 0.0, step = 2.0 * 3.14159265358979 * 440.0 / j->rate;
            double gain = 0.0; // fade in/out
            const double target = 0.125; // about -18 dBFS
            bool stopping = false;
            BYTE* d = nullptr;
            if (SUCCEEDED(st.render->GetBuffer(N, &d))) st.render->ReleaseBuffer(N, AUDCLNT_BUFFERFLAGS_SILENT);
            st.Start();
            HANDLE h[2] = {j->stopEvt, evt};
            bool done = false;
            while (!done) {
                DWORD r = WaitForMultipleObjects(2, h, FALSE, 2000);
                if (r == WAIT_OBJECT_0) stopping = true;
                else if (r != WAIT_OBJECT_0 + 1) { if (r == WAIT_TIMEOUT) continue; break; }
                if (FAILED(st.render->GetBuffer(N, &d)) || !d) break;
                const double ramp = 1.0 / (0.02 * j->rate); // 20 ms
                for (uint32_t i = 0; i < N; ++i) {
                    gain += stopping ? -ramp : ramp;
                    if (gain > target) gain = target;
                    if (gain < 0.0) { gain = 0.0; if (stopping) done = true; }
                    int32_t v = fa::ClampToInt32((int64_t)(std::sin(phase) * gain * 2147483647.0));
                    phase += step;
                    if (phase > 6.283185307179586) phase -= 6.283185307179586;
                    for (uint32_t c = 0; c < j->ch; ++c) tmp[(size_t)i * j->ch + c] = (c < 2) ? v : 0;
                }
                Int32ToDevice(tmp.data(), j->fmt, N * j->ch, d);
                st.render->ReleaseBuffer(N, 0);
            }
            st.Stop();
        }
    }
    CloseHandle(evt);
    PostMessageW(j->notify, WM_TONE_DONE, (WPARAM)result, 0);
    return 0;
}

// ---------------------------------------------------------------------------------------------
// Panel
// ---------------------------------------------------------------------------------------------
class Panel {
public:
    bool Create(HINSTANCE inst);
    int Run();

private:
    static LRESULT CALLBACK WndProcThunk(HWND, UINT, WPARAM, LPARAM);
    LRESULT WndProc(HWND, UINT, WPARAM, LPARAM);

    // setup
    void BuildControls();
    void LoadAll();
    void Reprobe();
    void ReadControls();
    void WriteControls();
    void RefreshDeviceItems();

    // interaction
    int HitTest(float x, float y) const;
    void OnDown(float x, float y);
    void OnMove(float x, float y);
    void OnUp(float x, float y);
    void OnWheel(float x, float y, int delta);
    void Changed(int id);
    void Click(int id, float x, float y);
    void DoApply();
    void DoCheck();
    void DoTest();
    void DoReset();
    void SetSliderFromX(float x);

    // stats
    void Tick();
    void OpenStats();

    // drawing
    void Paint(HDC hdc);
    void Draw(Graphics& g);
    void Card(Graphics& g, RectF r, const wchar_t* title);
    void Label(Graphics& g, const std::wstring& s, RectF r, const Font& f, Color c, StringAlignment h = StringAlignmentNear,
               StringAlignment v = StringAlignmentCenter);
    void DrawCtl(Graphics& g, int id);
    void DrawPopup(Graphics& g);
    void Meter(Graphics& g, float x, float y, float w, const wchar_t* name, double level);
    std::wstring StepText(int id, int v) const;
    RectF PopupRect(int id) const;

    Ctl& C(int id) { return c_[id]; }
    const Ctl& C(int id) const { return c_[id]; }
    float Scale() const { return scale_; }

    HWND hwnd_ = nullptr;
    float scale_ = 1.f;
    Ctl c_[ID__COUNT];
    Settings cur_;
    bool dirty_ = false;
    int hot_ = -1, drag_ = -1, open_ = -1;
    int hotPopup_ = -1;

    std::vector<DeviceInfo> inDevs_, outDevs_;
    std::vector<DevFmt> inFmts_, outFmts_;
    std::vector<uint32_t> steps_;
    uint32_t minFrames_ = 0;
    bool fmtUnverified_ = false;
    bool probeBlind_ = false;

    std::wstring checkText_;
    Color checkColor_ = cDim;

    // stats
    HANDLE statsMap_ = nullptr;
    SharedStats* ss_ = nullptr;
    double level_[4] = {};
    bool running_ = false;
    int cpu_ = 0, xruns_ = 0;
    uint32_t liveRate_ = 0, liveFrames_ = 0;
    int liveInLat_ = 0, liveOutLat_ = 0;
    bool needRedraw_ = true;

    // tone
    ToneJob* tone_ = nullptr;

    // drawing resources
    std::unique_ptr<FontFamily> fam_;
    std::unique_ptr<Font> fTitle_, fBody_, fSmall_, fBig_, fBold_, fTiny_;
    HBITMAP bmp_ = nullptr;
    HDC memDc_ = nullptr;
    int bw_ = 0, bh_ = 0;
};

// ---- geometry helpers --------------------------------------------------------------------------
static void RoundPath(GraphicsPath& p, RectF r, float rad) {
    float d = rad * 2;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    p.CloseFigure();
}
static void FillRound(Graphics& g, RectF r, float rad, Color c) {
    GraphicsPath p;
    RoundPath(p, r, rad);
    SolidBrush b(c);
    g.FillPath(&b, &p);
}
static void StrokeRound(Graphics& g, RectF r, float rad, Color c, float w = 1.f) {
    GraphicsPath p;
    RoundPath(p, r, rad);
    Pen pen(c, w);
    g.DrawPath(&pen, &p);
}
static bool In(const RectF& r, float x, float y) { return x >= r.X && x < r.GetRight() && y >= r.Y && y < r.GetBottom(); }

// ---- setup ---------------------------------------------------------------------------------------
void Panel::BuildControls() {
    const float x0 = 32, x1 = 548;
    auto set = [&](int id, Type t, RectF r) {
        c_[id] = Ctl();
        c_[id].type = t;
        c_[id].r = r;
    };
    // Devices card (y=84)
    set(ID_INTOG, T_Toggle, RectF(x0 + 20, 84 + 49, 38, 22));
    set(ID_INDEV, T_Drop, RectF(x0 + 130, 84 + 44, 350, 32));
    set(ID_OUTTOG, T_Toggle, RectF(x0 + 20, 84 + 91, 38, 22));
    set(ID_OUTDEV, T_Drop, RectF(x0 + 130, 84 + 86, 350, 32));
    // Rate + format card (y=232)
    set(ID_RATE, T_Seg, RectF(x0 + 20, 232 + 40, 460, 34));
    for (int i = 0; i < 6; ++i) c_[ID_RATE].items.push_back(kRateLabels[i]);
    c_[ID_RATE].itemOk.assign(6, 1);
    set(ID_INFMT, T_Drop, RectF(x0 + 20, 232 + 104, 222, 32));
    set(ID_OUTFMT, T_Drop, RectF(x0 + 258, 232 + 104, 222, 32));
    // Buffer card (y=392)
    set(ID_BUF, T_Slider, RectF(x0 + 20, 392 + 108, 460, 28));
    // Advanced card (y=290)
    const float ay = 290 + 46, ah = 34;
    auto stepper = [&](int id, int row, int mn, int mx, int st) {
        set(id, T_Step, RectF(x1 + 132, ay + row * ah, 148, 26));
        c_[id].minv = mn; c_[id].maxv = mx; c_[id].step = st;
    };
    stepper(ID_SAFETY, 0, 0, 4, 1);
    stepper(ID_OFFSET, 1, -1024, 1024, 8);
    stepper(ID_INTRIM, 2, -240, 120, 5);
    stepper(ID_OUTTRIM, 3, -240, 120, 5);
    stepper(ID_INCH, 4, 1, 8, 1);
    stepper(ID_OUTCH, 5, 1, 8, 1);
    set(ID_PRIO, T_Toggle, RectF(x1 + 242, ay + 6 * ah + 2, 38, 22));
    // Buttons (y=598)
    auto button = [&](int id, float x, float w, const wchar_t* t, bool primary) {
        set(id, T_Button, RectF(x, 598, w, 36));
        c_[id].label = t;
        c_[id].primary = primary;
    };
    button(ID_APPLY, 748, 100, L"Apply", true);
    button(ID_CHECK, 644, 96, L"Check", false);
    button(ID_TEST, 524, 112, L"Test tone", false);
    button(ID_RESET, 444, 72, L"Reset", false);
}

std::wstring Panel::StepText(int id, int v) const {
    wchar_t b[48];
    switch (id) {
    case ID_SAFETY: swprintf(b, 48, L"%d block%ls", v, v == 1 ? L"" : L"s"); break;
    case ID_OFFSET: swprintf(b, 48, L"%+d smp", v); break;
    case ID_INTRIM:
    case ID_OUTTRIM: swprintf(b, 48, L"%+.1f dB", v / 10.0); break;
    default: swprintf(b, 48, L"%d", v); break;
    }
    return b;
}

void Panel::LoadAll() {
    LoadSettings(cur_);
    ResolveDefaultDevices(cur_);
    inDevs_ = EnumDevices(true);
    outDevs_ = EnumDevices(false);
    RefreshDeviceItems();
    WriteControls(); // widgets must hold the saved values before Reprobe() reads them back
    Reprobe();
    dirty_ = false;
}

void Panel::RefreshDeviceItems() {
    auto fill = [&](int id, const std::vector<DeviceInfo>& devs, const std::wstring& cur) {
        Ctl& c = C(id);
        c.items.clear();
        c.sel = -1;
        for (size_t i = 0; i < devs.size(); ++i) {
            c.items.push_back(devs[i].name);
            if (devs[i].id == cur) c.sel = (int)i;
        }
        if (devs.empty()) c.items.push_back(L"No devices found");
    };
    fill(ID_INDEV, inDevs_, cur_.inDevice);
    fill(ID_OUTDEV, outDevs_, cur_.outDevice);
}

// Pull values out of the widgets into cur_.
void Panel::ReadControls() {
    cur_.inEnabled = C(ID_INTOG).on;
    cur_.outEnabled = C(ID_OUTTOG).on;
    if (C(ID_INDEV).sel >= 0 && C(ID_INDEV).sel < (int)inDevs_.size()) cur_.inDevice = inDevs_[C(ID_INDEV).sel].id;
    if (C(ID_OUTDEV).sel >= 0 && C(ID_OUTDEV).sel < (int)outDevs_.size()) cur_.outDevice = outDevs_[C(ID_OUTDEV).sel].id;
    if (C(ID_RATE).sel >= 0) cur_.sampleRate = kRates[C(ID_RATE).sel];
    if (C(ID_INFMT).sel >= 0 && C(ID_INFMT).sel < (int)inFmts_.size()) cur_.inFmt = inFmts_[C(ID_INFMT).sel];
    if (C(ID_OUTFMT).sel >= 0 && C(ID_OUTFMT).sel < (int)outFmts_.size()) cur_.outFmt = outFmts_[C(ID_OUTFMT).sel];
    if (C(ID_BUF).sel >= 0 && C(ID_BUF).sel < (int)steps_.size()) cur_.bufferFrames = steps_[C(ID_BUF).sel];
    cur_.inputSafety = (uint32_t)C(ID_SAFETY).value;
    cur_.latencyOffset = C(ID_OFFSET).value;
    cur_.inTrimDb10 = C(ID_INTRIM).value;
    cur_.outTrimDb10 = C(ID_OUTTRIM).value;
    cur_.inCh = (uint32_t)C(ID_INCH).value;
    cur_.outCh = (uint32_t)C(ID_OUTCH).value;
    cur_.threadMode = C(ID_PRIO).on ? 1 : 0;
}

void Panel::WriteControls() {
    C(ID_INTOG).on = cur_.inEnabled;
    C(ID_OUTTOG).on = cur_.outEnabled;
    C(ID_RATE).sel = -1;
    for (int i = 0; i < 6; ++i)
        if (kRates[i] == cur_.sampleRate) C(ID_RATE).sel = i;
    C(ID_SAFETY).value = (int)cur_.inputSafety;
    C(ID_OFFSET).value = cur_.latencyOffset;
    C(ID_INTRIM).value = cur_.inTrimDb10;
    C(ID_OUTTRIM).value = cur_.outTrimDb10;
    C(ID_INCH).value = (int)cur_.inCh;
    C(ID_OUTCH).value = (int)cur_.outCh;
    C(ID_PRIO).on = cur_.threadMode == 1;
    C(ID_INDEV).enabled = cur_.inEnabled;
    C(ID_OUTDEV).enabled = cur_.outEnabled;
    C(ID_INFMT).enabled = cur_.inEnabled;
    C(ID_OUTFMT).enabled = cur_.outEnabled;
    C(ID_INCH).enabled = cur_.inEnabled;
    C(ID_INTRIM).enabled = cur_.inEnabled;
    C(ID_SAFETY).enabled = cur_.inEnabled;
    C(ID_OUTCH).enabled = cur_.outEnabled;
    C(ID_OUTTRIM).enabled = cur_.outEnabled;
}

// Ask the hardware what it can do and make the widgets consistent with the answer.
void Panel::Reprobe() {
    ReadControls();
    ExclusiveProbe pin, pout;
    const bool haveIn = cur_.inEnabled && pin.Open(cur_.inDevice);
    const bool haveOut = cur_.outEnabled && pout.Open(cur_.outDevice);
    probeBlind_ = (cur_.inEnabled && !haveIn) || (cur_.outEnabled && !haveOut);

    // 1. sample rates every enabled endpoint can do at the current channel count
    bool ok[6];
    int firstOk = -1;
    for (int i = 0; i < 6; ++i) {
        ok[i] = true;
        if (haveIn) ok[i] = ok[i] && pin.SupportsAnyFormat(kRates[i], cur_.inCh);
        if (haveOut) ok[i] = ok[i] && pout.SupportsAnyFormat(kRates[i], cur_.outCh);
        if (probeBlind_) ok[i] = true;
        if (ok[i] && firstOk < 0) firstOk = i;
    }
    bool curOk = false;
    for (int i = 0; i < 6; ++i)
        if (kRates[i] == cur_.sampleRate && ok[i]) curOk = true;
    if (!curOk && firstOk >= 0) {
        int pick = ok[1] ? 1 : firstOk; // prefer 48 kHz
        cur_.sampleRate = kRates[pick];
    }
    for (int i = 0; i < 6; ++i) C(ID_RATE).itemOk[i] = ok[i];

    // 2. channel limits
    auto maxCh = [&](const ExclusiveProbe& p, bool have) {
        if (!have) return 8u;
        for (uint32_t ch = 8; ch >= 1; --ch)
            if (p.SupportsAnyFormat(cur_.sampleRate, ch)) return ch;
        return 2u;
    };
    C(ID_INCH).maxv = (int)maxCh(pin, haveIn);
    C(ID_OUTCH).maxv = (int)maxCh(pout, haveOut);
    cur_.inCh = ClampU(cur_.inCh, 1, (uint32_t)C(ID_INCH).maxv);
    cur_.outCh = ClampU(cur_.outCh, 1, (uint32_t)C(ID_OUTCH).maxv);

    // 3. sample formats at (rate, channels)
    fmtUnverified_ = false;
    auto formats = [&](const ExclusiveProbe& p, bool have, uint32_t ch, std::vector<DevFmt>& out) {
        out.clear();
        if (have)
            for (int f = 0; f < kDevFmtCount; ++f)
                if (p.Supports(cur_.sampleRate, (DevFmt)f, ch)) out.push_back((DevFmt)f);
        if (out.empty()) {
            for (int f = 0; f < kDevFmtCount; ++f) out.push_back((DevFmt)f);
            fmtUnverified_ = true;
        }
    };
    formats(pin, haveIn, cur_.inCh, inFmts_);
    formats(pout, haveOut, cur_.outCh, outFmts_);
    auto fixFmt = [&](DevFmt& cur, const std::vector<DevFmt>& l, int id) {
        int idx = -1;
        for (size_t i = 0; i < l.size(); ++i)
            if (l[i] == cur) idx = (int)i;
        if (idx < 0) { idx = 0; cur = l[0]; }
        Ctl& c = C(id);
        c.items.clear();
        for (auto f : l) c.items.push_back(FmtName(f));
        c.sel = idx;
    };
    fixFmt(cur_.inFmt, inFmts_, ID_INFMT);
    fixFmt(cur_.outFmt, outFmts_, ID_OUTFMT);

    // 4. buffer sizes the endpoints accept
    minFrames_ = 0;
    if (haveIn) minFrames_ = std::max(minFrames_, pin.MinFrames(cur_.sampleRate));
    if (haveOut) minFrames_ = std::max(minFrames_, pout.MinFrames(cur_.sampleRate));
    steps_.clear();
    for (uint32_t s : kBufSteps)
        if (s >= minFrames_) steps_.push_back(s);
    if (steps_.empty()) steps_.push_back(kBufSteps[sizeof(kBufSteps) / sizeof(kBufSteps[0]) - 1]);
    int bi = (int)steps_.size() - 1;
    for (size_t i = 0; i < steps_.size(); ++i)
        if (steps_[i] >= cur_.bufferFrames) { bi = (int)i; break; }
    C(ID_BUF).sel = bi;
    C(ID_BUF).maxv = (int)steps_.size() - 1;
    cur_.bufferFrames = steps_[bi];

    WriteControls();
    needRedraw_ = true;
}

// ---- interaction -----------------------------------------------------------------------------------
int Panel::HitTest(float x, float y) const {
    for (int i = 0; i < ID__COUNT; ++i) {
        const Ctl& c = c_[i];
        RectF r = c.r;
        if (c.type == T_Slider) { r.Y -= 10; r.Height += 24; }
        if (In(r, x, y)) return i;
    }
    return -1;
}

RectF Panel::PopupRect(int id) const {
    const Ctl& c = C(id);
    const float rowH = 30;
    float h = std::max<size_t>(1, c.items.size()) * rowH + 8;
    float y = c.r.GetBottom() + 6;
    if (y + h > kH - 8) y = c.r.Y - 6 - h;
    return RectF(c.r.X, y, c.r.Width, h);
}

void Panel::SetSliderFromX(float x) {
    Ctl& c = C(ID_BUF);
    const int n = (int)steps_.size();
    if (n < 2) return;
    float t = (x - (c.r.X + 10)) / (c.r.Width - 20);
    t = std::min(1.f, std::max(0.f, t));
    int idx = (int)std::lround(t * (n - 1));
    if (idx != c.sel) {
        c.sel = idx;
        Changed(ID_BUF);
    }
}

void Panel::OnDown(float x, float y) {
    // an open dropdown swallows the click
    if (open_ >= 0) {
        Ctl& c = C(open_);
        RectF pr = PopupRect(open_);
        int id = open_;
        open_ = -1;
        if (In(pr, x, y)) {
            int row = (int)((y - pr.Y - 4) / 30);
            if (row >= 0 && row < (int)c.items.size() && (c.itemOk.empty() || c.itemOk[row] != 0)) {
                if (!((id == ID_INDEV && inDevs_.empty()) || (id == ID_OUTDEV && outDevs_.empty()))) {
                    c.sel = row;
                    Changed(id);
                }
            }
        }
        needRedraw_ = true;
        return;
    }
    int id = HitTest(x, y);
    if (id < 0) return;
    Ctl& c = C(id);
    if (!c.enabled) return;
    switch (c.type) {
    case T_Slider:
        drag_ = id;
        SetCapture(hwnd_);
        SetSliderFromX(x);
        break;
    default: Click(id, x, y); break;
    }
    needRedraw_ = true;
}

void Panel::Click(int id, float x, float y) {
    (void)y;
    Ctl& c = C(id);
    switch (c.type) {
    case T_Toggle:
        c.on = !c.on;
        Changed(id);
        break;
    case T_Drop: open_ = id; break;
    case T_Seg: {
        const int n = (int)c.items.size();
        int i = (int)((x - c.r.X) / (c.r.Width / n));
        i = std::max(0, std::min(n - 1, i));
        if (c.itemOk[i]) {
            c.sel = i;
            Changed(id);
        }
        break;
    }
    case T_Step: {
        int d = 0;
        if (x < c.r.X + 34) d = -c.step;
        else if (x > c.r.GetRight() - 34) d = c.step;
        if (d) {
            c.value = std::max(c.minv, std::min(c.maxv, c.value + d));
            Changed(id);
        }
        break;
    }
    case T_Button:
        if (id == ID_APPLY) DoApply();
        else if (id == ID_CHECK) DoCheck();
        else if (id == ID_TEST) DoTest();
        else if (id == ID_RESET) DoReset();
        break;
    default: break;
    }
}

void Panel::OnMove(float x, float y) {
    int h = (open_ >= 0) ? -1 : HitTest(x, y);
    int hp = -1;
    if (open_ >= 0) {
        RectF pr = PopupRect(open_);
        if (In(pr, x, y)) hp = (int)((y - pr.Y - 4) / 30);
    }
    if (h != hot_ || hp != hotPopup_) {
        hot_ = h;
        hotPopup_ = hp;
        needRedraw_ = true;
    }
    if (drag_ == ID_BUF) SetSliderFromX(x);
}

void Panel::OnUp(float, float) {
    if (drag_ >= 0) {
        drag_ = -1;
        ReleaseCapture();
        needRedraw_ = true;
    }
}

void Panel::OnWheel(float x, float y, int delta) {
    int id = HitTest(x, y);
    if (id < 0 || !C(id).enabled) return;
    Ctl& c = C(id);
    int dir = delta > 0 ? 1 : -1;
    if (c.type == T_Step) {
        c.value = std::max(c.minv, std::min(c.maxv, c.value + dir * c.step));
        Changed(id);
    } else if (c.type == T_Slider) {
        int n = (int)steps_.size();
        int idx = std::max(0, std::min(n - 1, c.sel + dir));
        if (idx != c.sel) {
            c.sel = idx;
            Changed(id);
        }
    }
    needRedraw_ = true;
}

void Panel::Changed(int id) {
    dirty_ = true;
    checkText_.clear();
    switch (id) {
    case ID_INTOG:
    case ID_OUTTOG:
    case ID_INDEV:
    case ID_OUTDEV:
    case ID_RATE:
    case ID_INCH:
    case ID_OUTCH: Reprobe(); break;
    default: ReadControls(); break;
    }
    needRedraw_ = true;
}

void Panel::DoApply() {
    ReadControls();
    if (!cur_.inEnabled && !cur_.outEnabled) {
        checkText_ = L"Enable at least one of input / output.";
        checkColor_ = cBad;
        return;
    }
    if (SaveSettings(cur_)) {
        NotifyDriverSettingsChanged();
        dirty_ = false;
        checkText_ = L"Saved. A running host will be asked to restart its audio engine.";
        checkColor_ = cOk;
    } else {
        checkText_ = L"Could not write settings to the registry.";
        checkColor_ = cBad;
    }
}

void Panel::DoCheck() {
    ReadControls();
    std::wstring msg;
    bool allOk = true;
    for (int dir = 0; dir < 2; ++dir) {
        const bool cap = dir == 0;
        if (cap ? !cur_.inEnabled : !cur_.outEnabled) continue;
        ExclusiveStream st;
        HRESULT hr = st.Open(cap ? cur_.inDevice : cur_.outDevice, cap,
                             cap ? MakeWfx(cur_.sampleRate, cur_.inFmt, cur_.inCh)
                                 : MakeWfx(cur_.sampleRate, cur_.outFmt, cur_.outCh),
                             cur_.bufferFrames, nullptr);
        wchar_t b[200];
        if (SUCCEEDED(hr)) {
            swprintf(b, 200, L"%ls OK, %u frames (%.2f ms)   ", cap ? L"Input" : L"Output", st.frames,
                     1000.0 * st.frames / cur_.sampleRate);
        } else {
            swprintf(b, 200, L"%ls: %ls   ", cap ? L"Input" : L"Output", HrText(hr).c_str());
            allOk = false;
        }
        msg += b;
    }
    if (msg.empty()) msg = L"Nothing enabled.";
    checkText_ = msg;
    checkColor_ = allOk ? cOk : cBad;
    needRedraw_ = true;
}

void Panel::DoTest() {
    if (tone_) { // stop
        SetEvent(tone_->stopEvt);
        return;
    }
    ReadControls();
    if (!cur_.outEnabled) {
        checkText_ = L"Enable the output first.";
        checkColor_ = cBad;
        return;
    }
    ToneJob* j = new ToneJob();
    j->device = cur_.outDevice;
    j->rate = cur_.sampleRate;
    j->frames = cur_.bufferFrames;
    j->ch = cur_.outCh;
    j->fmt = cur_.outFmt;
    j->trimQ16 = 65536;
    j->notify = hwnd_;
    j->stopEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    j->thread = CreateThread(nullptr, 0, ToneProc, j, 0, nullptr);
    if (!j->thread) {
        CloseHandle(j->stopEvt);
        delete j;
        return;
    }
    tone_ = j;
    C(ID_TEST).label = L"Stop tone";
    C(ID_TEST).primary = true;
    checkText_ = L"Playing 440 Hz on the left/right outputs.";
    checkColor_ = cDim;
    needRedraw_ = true;
}

void Panel::DoReset() {
    cur_ = Settings();
    ResolveDefaultDevices(cur_);
    RefreshDeviceItems();
    WriteControls();
    Reprobe();
    dirty_ = true;
    checkText_ = L"Defaults restored. Press Apply to save.";
    checkColor_ = cDim;
}

// ---- stats ------------------------------------------------------------------------------------------
void Panel::OpenStats() {
    if (ss_) return;
    HANDLE m = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kStatsMapName);
    if (!m) return;
    void* p = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedStats));
    if (!p) {
        CloseHandle(m);
        return;
    }
    statsMap_ = m;
    ss_ = (SharedStats*)p;
}

void Panel::Tick() {
    OpenStats();
    bool run = false;
    if (ss_ && ss_->magic == kStatsMagic) {
        run = ss_->running != 0;
        liveRate_ = ss_->sampleRate;
        liveFrames_ = ss_->frames;
        liveInLat_ = ss_->inLatencyFrames;
        liveOutLat_ = ss_->outLatencyFrames;
        int cpu = ss_->cpuPermille / 10, xr = ss_->xruns;
        if (cpu != cpu_ || xr != xruns_ || run != running_) needRedraw_ = true;
        cpu_ = cpu;
        xruns_ = xr;
        for (int i = 0; i < 4; ++i) {
            LONG* src = i < 2 ? (LONG*)&ss_->peakIn[i] : (LONG*)&ss_->peakOut[i - 2];
            double p = run ? InterlockedExchange(src, 0) / 32767.0 : 0.0;
            if (!run) InterlockedExchange(src, 0);
            double nl = std::max(p, level_[i] * 0.86);
            if (nl < 0.0005) nl = 0.0;
            if (std::fabs(nl - level_[i]) > 1e-4) needRedraw_ = true;
            level_[i] = nl;
        }
    } else {
        for (double& l : level_) {
            if (l != 0.0) needRedraw_ = true;
            l = 0.0;
        }
        if (running_) needRedraw_ = true;
    }
    running_ = run;
    if (needRedraw_) InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---- drawing ------------------------------------------------------------------------------------------
void Panel::Label(Graphics& g, const std::wstring& s, RectF r, const Font& f, Color c, StringAlignment h,
                  StringAlignment v) {
    StringFormat sf;
    sf.SetAlignment(h);
    sf.SetLineAlignment(v);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    SolidBrush b(c);
    g.DrawString(s.c_str(), -1, &f, r, &sf, &b);
}

void Panel::Card(Graphics& g, RectF r, const wchar_t* title) {
    FillRound(g, r, 14, cCard);
    StrokeRound(g, r, 14, cLine);
    Label(g, title, RectF(r.X + 20, r.Y + 14, r.Width - 40, 18), *fTiny_, cDim);
}

void Panel::Meter(Graphics& g, float x, float y, float w, const wchar_t* name, double level) {
    Label(g, name, RectF(x, y - 8, 40, 16), *fTiny_, cDim);
    const float bx = x + 44, bw = w - 44, bh = 6;
    FillRound(g, RectF(bx, y - bh / 2, bw, bh), 3, cField);
    if (level > 0.0) {
        double db = 20.0 * std::log10(std::max(level, 1e-6));
        float t = (float)std::min(1.0, std::max(0.0, (db + 60.0) / 60.0));
        if (t > 0.01f) FillRound(g, RectF(bx, y - bh / 2, std::max(bh, bw * t), bh), 3, level > 0.98 ? cBad : cAccent);
    }
}

void Panel::DrawCtl(Graphics& g, int id) {
    const Ctl& c = C(id);
    const bool hot = hot_ == id && c.enabled;
    const float a = c.enabled ? 1.f : 0.4f;
    auto fade = [&](Color col) { return Color((BYTE)(col.GetA() * a), col.GetR(), col.GetG(), col.GetB()); };

    switch (c.type) {
    case T_Toggle: {
        FillRound(g, c.r, c.r.Height / 2, c.on ? fade(cAccent) : fade(cFieldHot));
        float d = c.r.Height - 6;
        float x = c.on ? c.r.GetRight() - d - 3 : c.r.X + 3;
        SolidBrush b(c.on ? Color(255, 15, 16, 19) : fade(cDim));
        g.FillEllipse(&b, x, c.r.Y + 3, d, d);
        break;
    }
    case T_Drop: {
        FillRound(g, c.r, 8, hot || open_ == id ? fade(cFieldHot) : fade(cField));
        std::wstring t = (c.sel >= 0 && c.sel < (int)c.items.size()) ? c.items[c.sel] : L"Not connected";
        Label(g, t, RectF(c.r.X + 12, c.r.Y, c.r.Width - 36, c.r.Height), *fBody_,
              c.sel >= 0 ? fade(cText) : fade(cBad));
        // chevron
        Pen p(fade(cDim), 1.6f);
        float cx = c.r.GetRight() - 16, cy = c.r.Y + c.r.Height / 2;
        g.DrawLine(&p, cx - 4, cy - 2, cx, cy + 2);
        g.DrawLine(&p, cx, cy + 2, cx + 4, cy - 2);
        break;
    }
    case T_Seg: {
        FillRound(g, c.r, 8, fade(cField));
        const int n = (int)c.items.size();
        const float w = c.r.Width / n;
        for (int i = 0; i < n; ++i) {
            RectF cell(c.r.X + i * w + 3, c.r.Y + 3, w - 6, c.r.Height - 6);
            const bool sel = i == c.sel, ok = c.itemOk[i] != 0;
            if (sel) FillRound(g, cell, 6, cAccent);
            Label(g, c.items[i], cell, sel ? *fBold_ : *fBody_,
                  sel ? Color(255, 15, 16, 19) : (ok ? cText : Color(120, 133, 139, 151)), StringAlignmentCenter);
        }
        break;
    }
    case T_Slider: {
        const int n = (int)steps_.size();
        const float x0 = c.r.X + 10, x1 = c.r.GetRight() - 10, cy = c.r.Y + 10;
        FillRound(g, RectF(x0, cy - 2, x1 - x0, 4), 2, cField);
        if (n > 0) {
            float t = n > 1 ? (float)c.sel / (n - 1) : 0.f;
            float hx = x0 + t * (x1 - x0);
            FillRound(g, RectF(x0, cy - 2, hx - x0, 4), 2, cAccent);
            for (int i = 0; i < n; ++i) {
                float tx = x0 + (n > 1 ? (float)i / (n - 1) : 0.f) * (x1 - x0);
                SolidBrush tb(i <= c.sel ? cAccent : cLine);
                g.FillRectangle(&tb, tx - 0.5f, cy + 9, 1.f, 5.f);
                wchar_t b[16];
                swprintf(b, 16, L"%u", steps_[i]);
                Label(g, b, RectF(tx - 20, cy + 15, 40, 14), *fTiny_, i == c.sel ? cText : cDim, StringAlignmentCenter);
            }
            SolidBrush hb(cText);
            float r = (drag_ == id || hot) ? 9.f : 8.f;
            g.FillEllipse(&hb, hx - r, cy - r, 2 * r, 2 * r);
            SolidBrush hb2(cAccent);
            g.FillEllipse(&hb2, hx - 3.f, cy - 3.f, 6.f, 6.f);
        }
        break;
    }
    case T_Step: {
        FillRound(g, c.r, 8, fade(cField));
        const bool canDec = c.enabled && c.value > c.minv, canInc = c.enabled && c.value < c.maxv;
        Label(g, L"−", RectF(c.r.X, c.r.Y, 34, c.r.Height), *fBody_, canDec ? fade(cText) : Color(80, 133, 139, 151),
              StringAlignmentCenter);
        Label(g, L"+", RectF(c.r.GetRight() - 34, c.r.Y, 34, c.r.Height), *fBody_,
              canInc ? fade(cText) : Color(80, 133, 139, 151), StringAlignmentCenter);
        Label(g, StepText(id, c.value), RectF(c.r.X + 30, c.r.Y, c.r.Width - 60, c.r.Height), *fBody_, fade(cText),
              StringAlignmentCenter);
        break;
    }
    case T_Button: {
        Color bg = c.primary ? (c.enabled ? (hot ? Color(255, 150, 183, 255) : cAccent) : Color(255, 52, 66, 100))
                             : (hot ? cFieldHot : cField);
        FillRound(g, c.r, 10, bg);
        Label(g, c.label, c.r, *fBold_, c.primary ? Color(255, 15, 16, 19) : cText, StringAlignmentCenter);
        break;
    }
    }
}

void Panel::DrawPopup(Graphics& g) {
    if (open_ < 0) return;
    const Ctl& c = C(open_);
    RectF pr = PopupRect(open_);
    FillRound(g, RectF(pr.X + 1, pr.Y + 3, pr.Width, pr.Height), 10, Color(90, 0, 0, 0)); // soft shadow
    FillRound(g, pr, 10, Color(255, 28, 30, 37));
    StrokeRound(g, pr, 10, cLine);
    if (c.items.empty()) return;
    for (size_t i = 0; i < c.items.size(); ++i) {
        RectF row(pr.X + 4, pr.Y + 4 + i * 30, pr.Width - 8, 30);
        bool ok = c.itemOk.empty() || c.itemOk[i] != 0;
        if ((int)i == hotPopup_ && ok) FillRound(g, row, 6, cFieldHot);
        if ((int)i == c.sel) {
            SolidBrush b(cAccent);
            g.FillEllipse(&b, row.X + 8.f, row.Y + 12.f, 6.f, 6.f);
        }
        Label(g, c.items[i], RectF(row.X + 22, row.Y, row.Width - 28, row.Height), *fBody_, ok ? cText : cDim);
    }
}

void Panel::Draw(Graphics& g) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    SolidBrush bg(cBg);
    g.FillRectangle(&bg, 0.f, 0.f, kW, kH);

    // header
    {
        StringFormat tf(StringFormat::GenericTypographic());
        tf.SetLineAlignment(StringAlignmentCenter);
        RectF mb;
        g.MeasureString(L"11", -1, fTitle_.get(), PointF(0, 0), &tf, &mb);
        SolidBrush w(cText), a(cAccent);
        g.DrawString(L"11", -1, fTitle_.get(), RectF(32, 20, 200, 44), &tf, &w);
        g.DrawString(L"asio", -1, fTitle_.get(), RectF(32 + mb.Width + 1, 20, 300, 44), &tf, &a);
    }

    std::wstring status;
    Color dot = cDim;
    if (running_) {
        wchar_t b[160];
        const double r = liveRate_ ? liveRate_ : 48000.0;
        swprintf(b, 160, L"Streaming  ·  %.1f kHz  ·  %u smp  ·  in %.1f / out %.1f ms", r / 1000.0, liveFrames_,
                 1000.0 * liveInLat_ / r, 1000.0 * liveOutLat_ / r);
        status = b;
        dot = cOk;
    } else if (ss_) {
        status = L"Driver loaded  ·  stopped";
    } else {
        status = L"Driver idle";
    }
    {
        RectF pill(kW - 32 - 420, 28, 420, 28);
        Label(g, status, RectF(pill.X, pill.Y, pill.Width - 18, pill.Height), *fSmall_, cDim, StringAlignmentFar);
        SolidBrush b(dot);
        g.FillEllipse(&b, pill.GetRight() - 8, pill.Y + 10, 8.f, 8.f);
    }

    // cards
    Card(g, RectF(32, 84, 500, 132), L"DEVICES");
    Card(g, RectF(32, 232, 500, 144), L"SAMPLE RATE  (kHz)  ·  FORMAT");
    Card(g, RectF(32, 392, 500, 180), L"BUFFER SIZE");
    Card(g, RectF(548, 84, 300, 190), L"LIVE");
    Card(g, RectF(548, 290, 300, 284), L"ADVANCED");

    Label(g, L"Input", RectF(32 + 72, 84 + 44, 56, 32), *fBody_, C(ID_INTOG).on ? cText : cDim);
    Label(g, L"Output", RectF(32 + 72, 84 + 86, 56, 32), *fBody_, C(ID_OUTTOG).on ? cText : cDim);
    Label(g, L"INPUT FORMAT", RectF(32 + 20, 232 + 86, 200, 14), *fTiny_, cDim);
    Label(g, L"OUTPUT FORMAT", RectF(32 + 258, 232 + 86, 200, 14), *fTiny_, cDim);

    // buffer readout
    {
        const double rate = cur_.sampleRate ? cur_.sampleRate : 48000;
        const double ms = 1000.0 * cur_.bufferFrames / rate;
        wchar_t b[64];
        swprintf(b, 64, L"%.2f ms", ms);
        Label(g, b, RectF(52, 392 + 38, 260, 56), *fBig_, cText);
        swprintf(b, 64, L"%u samples", cur_.bufferFrames);
        Label(g, b, RectF(52 + 220, 392 + 44, 240, 22), *fBody_, cDim, StringAlignmentFar);
        const double rt = ((2.0 + cur_.inputSafety) * cur_.bufferFrames) * 1000.0 / rate;
        swprintf(b, 64, L"round-trip ≈ %.1f ms + hardware", rt);
        Label(g, b, RectF(52 + 160, 392 + 66, 300, 22), *fSmall_, cDim, StringAlignmentFar);
    }

    // live meters
    Meter(g, 568, 84 + 52, 260, L"IN L", level_[0]);
    Meter(g, 568, 84 + 80, 260, L"IN R", level_[1]);
    Meter(g, 568, 84 + 108, 260, L"OUT L", level_[2]);
    Meter(g, 568, 84 + 136, 260, L"OUT R", level_[3]);
    {
        wchar_t b[96];
        swprintf(b, 96, L"XRUNS  %d", xruns_);
        Label(g, b, RectF(568, 84 + 156, 120, 20), *fTiny_, xruns_ > 0 && running_ ? cBad : cDim);
        swprintf(b, 96, L"CPU  %d%%", cpu_);
        Label(g, b, RectF(700, 84 + 156, 128, 20), *fTiny_, cpu_ > 80 && running_ ? cBad : cDim, StringAlignmentFar);
    }

    // advanced labels
    const wchar_t* names[7] = {L"Input safety", L"Latency offset", L"Input trim", L"Output trim",
                               L"Input channels", L"Output channels", L"Critical priority"};
    const float ay = 290 + 46, ah = 34;
    for (int i = 0; i < 7; ++i)
        Label(g, names[i], RectF(568, ay + i * ah, 108, 26), *fBody_, cDim);

    // bottom status
    {
        std::wstring t = checkText_;
        Color col = checkColor_;
        if (t.empty()) {
            if (dirty_) { t = L"Unsaved changes"; col = cAccent; }
            else if (fmtUnverified_ || probeBlind_) { t = L"Could not query the device. Is it plugged in / in use?"; col = cDim; }
            else if (minFrames_) {
                wchar_t b[96];
                swprintf(b, 96, L"Device minimum: %u samples at %u Hz", minFrames_, cur_.sampleRate);
                t = b;
            }
        }
        Label(g, t, RectF(32, 598, 366, 36), *fSmall_, col);
    }

    for (int i = 0; i < ID__COUNT; ++i) {
        if (i == ID_APPLY) {
            C(i).enabled = dirty_;
        }
        DrawCtl(g, i);
    }
    DrawPopup(g);
}

void Panel::Paint(HDC hdc) {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (!memDc_ || w != bw_ || h != bh_) {
        if (bmp_) DeleteObject(bmp_);
        if (memDc_) DeleteDC(memDc_);
        memDc_ = CreateCompatibleDC(hdc);
        bmp_ = CreateCompatibleBitmap(hdc, w, h);
        SelectObject(memDc_, bmp_);
        bw_ = w;
        bh_ = h;
    }
    {
        Graphics g(memDc_);
        g.ScaleTransform(scale_, scale_);
        Draw(g);
    }
    BitBlt(hdc, 0, 0, w, h, memDc_, 0, 0, SRCCOPY);
    needRedraw_ = false;
}

// ---- window ---------------------------------------------------------------------------------------------
LRESULT CALLBACK Panel::WndProcThunk(HWND h, UINT m, WPARAM w, LPARAM l) {
    Panel* p;
    if (m == WM_NCCREATE) {
        p = (Panel*)((CREATESTRUCTW*)l)->lpCreateParams;
        p->hwnd_ = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)p);
    } else {
        p = (Panel*)GetWindowLongPtrW(h, GWLP_USERDATA);
    }
    return p ? p->WndProc(h, m, w, l) : DefWindowProcW(h, m, w, l);
}

LRESULT Panel::WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto lx = [&](LPARAM lp) { return (float)(short)LOWORD(lp) / scale_; };
    auto ly = [&](LPARAM lp) { return (float)(short)HIWORD(lp) / scale_; };
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        Paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: OnDown(lx(l), ly(l)); if (needRedraw_) InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_MOUSEMOVE: OnMove(lx(l), ly(l)); if (needRedraw_) InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONUP: OnUp(lx(l), ly(l)); if (needRedraw_) InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_MOUSEWHEEL: {
        POINT pt = {(short)LOWORD(l), (short)HIWORD(l)};
        ScreenToClient(h, &pt);
        OnWheel(pt.x / scale_, pt.y / scale_, (short)HIWORD(w));
        if (needRedraw_) InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (w == VK_ESCAPE && open_ >= 0) { open_ = -1; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            bool hand = open_ >= 0 || (hot_ >= 0 && C(hot_).enabled);
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_TIMER: Tick(); return 0;
    case WM_TONE_DONE: {
        if (tone_) {
            WaitForSingleObject(tone_->thread, 2000);
            CloseHandle(tone_->thread);
            CloseHandle(tone_->stopEvt);
            delete tone_;
            tone_ = nullptr;
        }
        C(ID_TEST).label = L"Test tone";
        C(ID_TEST).primary = false;
        HRESULT hr = (HRESULT)w;
        if (FAILED(hr)) {
            checkText_ = L"Test tone: " + HrText(hr);
            checkColor_ = cBad;
        } else {
            checkText_.clear();
        }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_DESTROY:
        if (tone_) {
            SetEvent(tone_->stopEvt);
            WaitForSingleObject(tone_->thread, 2000);
        }
        KillTimer(h, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

bool Panel::Create(HINSTANCE inst) {
    HDC sdc = GetDC(nullptr);
    scale_ = GetDeviceCaps(sdc, LOGPIXELSX) / 96.0f;
    ReleaseDC(nullptr, sdc);

    fam_.reset(new FontFamily(L"Segoe UI"));
    fTitle_.reset(new Font(fam_.get(), 28, FontStyleBold, UnitPixel));
    fBig_.reset(new Font(fam_.get(), 44, FontStyleRegular, UnitPixel));
    fBody_.reset(new Font(fam_.get(), 13, FontStyleRegular, UnitPixel));
    fBold_.reset(new Font(fam_.get(), 13, FontStyleBold, UnitPixel));
    fSmall_.reset(new Font(fam_.get(), 12, FontStyleRegular, UnitPixel));
    fTiny_.reset(new Font(fam_.get(), 11, FontStyleBold, UnitPixel));

    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = WndProcThunk;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"FifineAmpliPanelWnd";
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = {0, 0, (LONG)(kW * scale_), (LONG)(kH * scale_)};
    AdjustWindowRect(&r, style, FALSE);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"11asio", style, (sw - ww) / 2, (sh - wh) / 2, ww, wh,
                            nullptr, nullptr, inst, this);
    if (!hwnd_) return false;

    BOOL dark = TRUE; // dark title bar (attribute 20 on Win10 2004+/11, 19 on older builds)
    DwmSetWindowAttribute(hwnd_, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd_, 19, &dark, sizeof(dark));

    BuildControls();
    LoadAll();
    ShowWindow(hwnd_, SW_SHOW);
    SetTimer(hwnd_, 1, 33, nullptr);
    return true;
}

int Panel::Run() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (ss_) UnmapViewOfFile(ss_);
    if (statsMap_) CloseHandle(statsMap_);
    if (bmp_) DeleteObject(bmp_);
    if (memDc_) DeleteDC(memDc_);
    return (int)msg.wParam;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetProcessDPIAware();
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\FifineAmpliPanel.Single");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"FifineAmpliPanelWnd", nullptr);
        if (other) {
            ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }
    ComInit com(COINIT_APARTMENTTHREADED);
    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    GdiplusStartup(&token, &gsi, nullptr);
    int rc = 0;
    {
        Panel panel;
        if (panel.Create(inst)) rc = panel.Run();
        else rc = 1;
    } // Panel (and its GDI+ fonts) is destroyed before GDI+ shuts down
    GdiplusShutdown(token);
    if (mutex) CloseHandle(mutex);
    return rc;
}

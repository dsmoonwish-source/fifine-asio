// driver.cpp — IASIO implementation, COM class factory and registration for "Fifine Ampli 1 ASIO".
#include "engine.h"

#include <olectl.h>
#include <shellapi.h>

#include <cstdio>
#include <new>
#include <string>
#include <vector>

using namespace fa;
using namespace fa::asio;

static HMODULE g_module = nullptr;
static volatile LONG g_objects = 0;
static volatile LONG g_locks = 0;

static std::wstring ModuleDir() {
    wchar_t path[MAX_PATH * 2] = {};
    GetModuleFileNameW(g_module, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    std::wstring s = path;
    size_t p = s.find_last_of(L"\\/");
    return p == std::wstring::npos ? L"." : s.substr(0, p);
}

// Bounded copy that does not depend on the optional *_s secure-CRT functions (absent in some MinGW builds).
static void CopyStr(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

static std::string ToAnsi(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s((size_t)(n > 0 ? n : 1), '\0');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.resize(strlen(s.c_str()));
    return s;
}

// ================================================================================================
class FifineDriver final : public IASIO {
public:
    FifineDriver() {
        InterlockedIncrement(&g_objects);
        InitializeCriticalSection(&cs_);
    }
    ~FifineDriver() {
        Shutdown();
        DeleteCriticalSection(&cs_);
        InterlockedDecrement(&g_objects);
    }

    // ---- IUnknown -------------------------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        // ASIO hosts pass the driver CLSID as the interface id.
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, CLSID_FifineAmpliAsio)) {
            *ppv = static_cast<IASIO*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return (ULONG)r;
    }

    // ---- IASIO ----------------------------------------------------------------------------------
    Bool init(void* sysHandle) override {
        (void)sysHandle;
        Shutdown();
        errMsg_.clear();
        ComInit com(COINIT_APARTMENTTHREADED); // may fail with RPC_E_CHANGED_MODE; COM is still usable

        LoadSettings(s_);
        ResolveDefaultDevices(s_);
        if (!s_.inEnabled && !s_.outEnabled) {
            errMsg_ = L"Both input and output are disabled. Open the control panel and enable one.";
            return kFalse;
        }
        if ((s_.inEnabled && s_.inDevice.empty()) || (s_.outEnabled && s_.outDevice.empty())) {
            errMsg_ = L"No audio device found. Check that the Ampli 1 is plugged in.";
            return kFalse;
        }

        // Which standard rates do all enabled endpoints accept in exclusive mode?
        static const uint32_t kRates[] = {44100, 48000, 88200, 96000, 176400, 192000};
        rates_.clear();
        for (uint32_t r : kRates) {
            bool ok = true;
            if (s_.outEnabled) ok = ok && IsFormatSupportedExclusive(s_.outDevice, MakeWfx(r, s_.outFmt, s_.outCh));
            if (s_.inEnabled) ok = ok && IsFormatSupportedExclusive(s_.inDevice, MakeWfx(r, s_.inFmt, s_.inCh));
            if (ok) rates_.push_back(r);
        }
        rate_ = s_.sampleRate;
        if (!rates_.empty() && !RateSupported(rate_)) rate_ = rates_[0];

        std::wstring why;
        if (!ResolveFrames(why)) {
            errMsg_ = why;
            return kFalse;
        }

        resetEvt_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        changedEvt_ = CreateEventW(nullptr, FALSE, FALSE, kChangedEventName);
        quitEvt_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (resetEvt_ && changedEvt_ && quitEvt_) watcher_ = CreateThread(nullptr, 0, WatcherEntry, this, 0, nullptr);

        initialized_ = true;
        return kTrue;
    }

    void getDriverName(char* name) override { CopyStr(name, 32, kDriverNameA); }
    Long getDriverVersion() override { return 1; }
    void getErrorMessage(char* string) override {
        std::string a = ToAnsi(errMsg_.empty() ? std::wstring(L"No error") : errMsg_);
        CopyStr(string, 124, a.c_str());
    }

    Error start() override {
        if (!initialized_ || !created_) return ASE_NotPresent;
        return SUCCEEDED(engine_.Start()) ? ASE_OK : ASE_HWMalfunction;
    }
    Error stop() override {
        if (!initialized_ || !created_) return ASE_NotPresent;
        engine_.Stop();
        return ASE_OK;
    }

    Error getChannels(Long* in, Long* out) override {
        if (!initialized_) return ASE_NotPresent;
        if (in) *in = s_.inEnabled ? (Long)s_.inCh : 0;
        if (out) *out = s_.outEnabled ? (Long)s_.outCh : 0;
        return ASE_OK;
    }

    Error getLatencies(Long* in, Long* out) override {
        if (!initialized_) return ASE_NotPresent;
        if (created_) {
            if (in) *in = engine_.InputLatencyFrames();
            if (out) *out = engine_.OutputLatencyFrames();
        } else { // estimate until the streams are open
            if (in) *in = std::max<Long>(0, (Long)(frames_ * (1 + s_.inputSafety)) + s_.latencyOffset);
            if (out) *out = std::max<Long>(0, (Long)frames_ + s_.latencyOffset);
        }
        return ASE_OK;
    }

    Error getBufferSize(Long* mn, Long* mx, Long* pref, Long* gran) override {
        if (!initialized_) return ASE_NotPresent;
        // Fixed size: the period is chosen in the control panel (WASAPI exclusive is tied to it).
        if (mn) *mn = (Long)frames_;
        if (mx) *mx = (Long)frames_;
        if (pref) *pref = (Long)frames_;
        if (gran) *gran = 0;
        return ASE_OK;
    }

    Error canSampleRate(double r) override {
        if (!initialized_) return ASE_NotPresent;
        return RateSupported((uint32_t)(r + 0.5)) ? ASE_OK : ASE_NoClock;
    }
    Error getSampleRate(double* r) override {
        if (!initialized_) return ASE_NotPresent;
        if (r) *r = (double)rate_;
        return ASE_OK;
    }
    Error setSampleRate(double r) override {
        if (!initialized_) return ASE_NotPresent;
        const uint32_t nr = (uint32_t)(r + 0.5);
        if (!RateSupported(nr)) return ASE_NoClock;
        if (nr == rate_) return ASE_OK;
        rate_ = nr;
        std::wstring why;
        ResolveFrames(why); // the aligned period may change with the rate
        if (created_ && resetEvt_) SetEvent(resetEvt_); // host must rebuild the engine
        return ASE_OK;
    }

    Error getClockSources(ClockSource* c, Long* n) override {
        if (!c || !n || *n < 1) return ASE_InvalidParameter;
        c[0].index = 0;
        c[0].associatedChannel = -1;
        c[0].associatedGroup = -1;
        c[0].isCurrentSource = kTrue;
        CopyStr(c[0].name, sizeof(c[0].name), "Internal");
        *n = 1;
        return ASE_OK;
    }
    Error setClockSource(Long ref) override { return ref == 0 ? ASE_OK : ASE_InvalidParameter; }

    Error getSamplePosition(Samples* sp, TimeStamp* ts) override {
        if (!initialized_) return ASE_NotPresent;
        if (!engine_.IsRunning()) {
            if (sp) sp->hi = sp->lo = 0;
            if (ts) ts->hi = ts->lo = 0;
            return ASE_SPNotAdvancing;
        }
        engine_.GetPosition(sp, ts);
        return ASE_OK;
    }

    Error getChannelInfo(ChannelInfo* info) override {
        if (!initialized_ || !info) return ASE_NotPresent;
        const bool in = info->isInput != 0;
        const uint32_t count = in ? (s_.inEnabled ? s_.inCh : 0) : (s_.outEnabled ? s_.outCh : 0);
        if (info->channel < 0 || (uint32_t)info->channel >= count) return ASE_InvalidParameter;
        info->type = kSampleInt32LSB;
        info->channelGroup = 0;
        info->isActive = created_ ? (in ? engine_.InputActive((uint32_t)info->channel)
                                        : engine_.OutputActive((uint32_t)info->channel))
                                  : kFalse;
        char nm[32];
        if (count == 2) snprintf(nm, sizeof(nm), "%s %s", in ? "In" : "Out", info->channel == 0 ? "L" : "R");
        else snprintf(nm, sizeof(nm), "%s %d", in ? "In" : "Out", (int)info->channel + 1);
        CopyStr(info->name, sizeof(info->name), nm);
        return ASE_OK;
    }

    Error createBuffers(BufferInfo* infos, Long numChannels, Long bufferSize, Callbacks* cb) override {
        if (!initialized_) return ASE_NotPresent;
        if (!infos || numChannels <= 0 || !cb || !cb->bufferSwitch) return ASE_InvalidParameter;
        if ((uint32_t)bufferSize != frames_) return ASE_InvalidMode;
        if (created_) disposeBuffers();

        Engine::Params p;
        p.s = s_;
        p.rate = rate_;
        p.frames = frames_;
        std::wstring why;
        HRESULT hr = engine_.Create(p, infos, numChannels, cb, resetEvt_, why);
        if (FAILED(hr)) {
            errMsg_ = why.empty() ? HrText(hr) : why;
            return hr == E_INVALIDARG ? ASE_InvalidParameter : (hr == E_OUTOFMEMORY ? ASE_NoMemory : ASE_HWMalfunction);
        }
        EnterCriticalSection(&cs_);
        callbacks_ = cb;
        LeaveCriticalSection(&cs_);
        created_ = true;
        return ASE_OK;
    }

    Error disposeBuffers() override {
        if (!created_) return ASE_NotPresent;
        EnterCriticalSection(&cs_);
        callbacks_ = nullptr;
        LeaveCriticalSection(&cs_);
        engine_.Dispose();
        created_ = false;
        return ASE_OK;
    }

    Error controlPanel() override {
        std::wstring dir = ModuleDir();
        std::wstring exe = dir + L"\\" + kPanelExe;
        HINSTANCE r = ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
        return ((INT_PTR)r > 32) ? ASE_OK : ASE_NotPresent;
    }

    Error future(Long, void*) override { return ASE_NotPresent; }
    Error outputReady() override { return ASE_NotPresent; }

private:
    bool RateSupported(uint32_t r) const {
        if (rates_.empty()) return r == s_.sampleRate; // probing failed: trust the configured rate
        for (uint32_t x : rates_)
            if (x == r) return true;
        return false;
    }

    // Finds the real (device-aligned) period for the requested buffer size and rate.
    bool ResolveFrames(std::wstring& why) {
        uint32_t n = s_.bufferFrames;
        for (int pass = 0; pass < 4; ++pass) {
            bool changed = false;
            for (int dir = 0; dir < 2; ++dir) {
                const bool cap = dir == 1;
                if (cap ? !s_.inEnabled : !s_.outEnabled) continue;
                ExclusiveStream st;
                HRESULT hr = st.Open(cap ? s_.inDevice : s_.outDevice, cap,
                                     cap ? MakeWfx(rate_, s_.inFmt, s_.inCh) : MakeWfx(rate_, s_.outFmt, s_.outCh), n,
                                     nullptr);
                if (FAILED(hr)) {
                    why = std::wstring(cap ? L"Input " : L"Output ") + L"cannot be opened in exclusive mode: " +
                          HrText(hr) + L". Check the format/sample rate in the control panel.";
                    return false;
                }
                if (st.frames != n) {
                    n = st.frames;
                    changed = true;
                }
            }
            if (!changed) break;
        }
        frames_ = n;
        return true;
    }

    void Shutdown() {
        if (created_) disposeBuffers();
        if (quitEvt_) SetEvent(quitEvt_);
        if (watcher_) {
            WaitForSingleObject(watcher_, 3000);
            CloseHandle(watcher_);
            watcher_ = nullptr;
        }
        HANDLE* hs[] = {&resetEvt_, &changedEvt_, &quitEvt_};
        for (auto h : hs)
            if (*h) {
                CloseHandle(*h);
                *h = nullptr;
            }
        initialized_ = false;
    }

    static DWORD WINAPI WatcherEntry(LPVOID p) { return ((FifineDriver*)p)->Watch(); }
    // Turns "settings changed" / "device lost" into the ASIO reset request, off the audio thread.
    DWORD Watch() {
        HANDLE h[3] = {quitEvt_, changedEvt_, resetEvt_};
        for (;;) {
            DWORD r = WaitForMultipleObjects(3, h, FALSE, INFINITE);
            if (r == WAIT_OBJECT_0 || r == WAIT_FAILED) break;
            Callbacks* cb = nullptr;
            EnterCriticalSection(&cs_);
            cb = callbacks_;
            LeaveCriticalSection(&cs_);
            if (cb && cb->asioMessage) cb->asioMessage(kResetRequest, 0, nullptr, nullptr);
        }
        return 0;
    }

    LONG ref_ = 1;
    CRITICAL_SECTION cs_;
    bool initialized_ = false;
    bool created_ = false;
    Settings s_;
    uint32_t rate_ = 48000;
    uint32_t frames_ = 256;
    std::vector<uint32_t> rates_;
    std::wstring errMsg_;
    Engine engine_;
    Callbacks* callbacks_ = nullptr;
    HANDLE watcher_ = nullptr, resetEvt_ = nullptr, changedEvt_ = nullptr, quitEvt_ = nullptr;
};

// ================================================================================================
class Factory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return (ULONG)r;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        FifineDriver* d = new (std::nothrow) FifineDriver();
        if (!d) return E_OUTOFMEMORY;
        HRESULT hr = d->QueryInterface(riid, ppv);
        d->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_locks);
        else InterlockedDecrement(&g_locks);
        return S_OK;
    }

private:
    LONG ref_ = 1;
};

// ================================================================================================
static std::wstring ClsidString() {
    wchar_t buf[64] = {};
    StringFromGUID2(CLSID_FifineAmpliAsio, buf, 64);
    return buf;
}

static bool SetStr(HKEY k, const wchar_t* name, const std::wstring& v) {
    return RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t))) ==
           ERROR_SUCCESS;
}

static const wchar_t* kOldAsioKey = L"SOFTWARE\\ASIO\\Fifine Ampli 1 ASIO"; // pre-rename name

STDAPI DllRegisterServer() {
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, kOldAsioKey);
    const std::wstring clsid = ClsidString();
    wchar_t path[MAX_PATH * 2] = {};
    GetModuleFileNameW(g_module, path, (DWORD)(sizeof(path) / sizeof(path[0])));

    HKEY k = nullptr;
    std::wstring key = L"SOFTWARE\\Classes\\CLSID\\" + clsid;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return SELFREG_E_CLASS;
    SetStr(k, nullptr, kDriverName);
    RegCloseKey(k);

    key += L"\\InprocServer32";
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return SELFREG_E_CLASS;
    SetStr(k, nullptr, path);
    SetStr(k, L"ThreadingModel", L"Apartment");
    RegCloseKey(k);

    key = std::wstring(L"SOFTWARE\\ASIO\\") + kDriverName;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return SELFREG_E_CLASS;
    SetStr(k, L"CLSID", clsid);
    SetStr(k, L"Description", kDriverName);
    RegCloseKey(k);
    return S_OK;
}

STDAPI DllUnregisterServer() {
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, kOldAsioKey);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\Classes\\CLSID\\" + ClsidString()).c_str());
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, (std::wstring(L"SOFTWARE\\ASIO\\") + kDriverName).c_str());
    return S_OK;
}

STDAPI DllCanUnloadNow() { return (g_objects == 0 && g_locks == 0) ? S_OK : S_FALSE; }

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, CLSID_FifineAmpliAsio)) return CLASS_E_CLASSNOTAVAILABLE;
    Factory* f = new (std::nothrow) Factory();
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = inst;
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}

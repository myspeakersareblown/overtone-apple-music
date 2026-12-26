#include "viz.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <mutex>
#include <thread>
#include <vector>

#include "log.h"

using ot::log::Write;

namespace {

constexpr int kRate = 48000, kFft = 4096;
constexpr float kRange = 42;  // dB between a full bar and an empty one

struct State {
    std::thread thread;
    HANDLE stop = nullptr;
    std::mutex lock;
    ot::viz::Bars bars{};
};
// Never destroyed: a running std::thread must not be destructed while the process exits.
State& g = *new State();

void Fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const std::complex<float> step = std::polar(1.0f, -6.2831853f / len);
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w = 1;
            for (size_t k = 0; k < len / 2; ++k, w *= step) {
                const auto even = a[i + k], odd = a[i + k + len / 2] * w;
                a[i + k] = even + odd;
                a[i + k + len / 2] = even - odd;
            }
        }
    }
}

// Turns the newest kFft samples into bars. `loudest` follows the music, so quiet volumes still fill the bars.
class Analyzer {
public:
    void Add(const float* stereo, size_t frames) {  // null: silence
        for (size_t i = 0; i < frames; ++i) {
            ring_[at_] = stereo ? (stereo[2 * i] + stereo[2 * i + 1]) * 0.5f : 0.0f;
            at_ = (at_ + 1) % kFft;
        }
    }
    ot::viz::Bars Analyze() {
        for (int i = 0; i < kFft; ++i)
            work_[i] = ring_[(at_ + i) % kFft] * (0.5f - 0.5f * std::cos(6.2831853f * i / kFft));
        Fft(work_);
        ot::viz::Bars db{}, out{};
        float top = -200;
        for (int b = 0; b < ot::viz::kBars; ++b) {
            const float lo = Bin(b), hi = Bin(b + 1);
            float peak = Magnitude((lo + hi) / 2);
            for (int k = int(std::ceil(lo)); k < hi; ++k) peak = (std::max)(peak, std::abs(work_[k]));
            // music carries less energy the higher it goes: 3 dB an octave evens the bars out
            db[b] = 20 * std::log10(peak / (kFft / 4) + 1e-9f) + 3 * std::log2((lo + hi) / 2 / Bin(0));
            top = (std::max)(top, db[b]);
        }
        loudest_ = (std::max)(top, loudest_ - 0.03f);
        if (top < -75) return out;
        for (int b = 0; b < ot::viz::kBars; ++b) out[b] = std::clamp(1 + (db[b] - loudest_) / kRange, 0.0f, 1.0f);
        return out;
    }

private:
    static float Bin(int bar) { return 40 * std::pow(16000.0f / 40, float(bar) / ot::viz::kBars) * kFft / kRate; }
    float Magnitude(float bin) const {  // low bars are narrower than a bin: read between two
        const int k = int(bin);
        return std::abs(work_[k]) + (std::abs(work_[k + 1]) - std::abs(work_[k])) * (bin - k);
    }
    std::vector<float> ring_ = std::vector<float>(kFft);
    std::vector<std::complex<float>> work_ = std::vector<std::complex<float>>(kFft);
    size_t at_ = 0;
    float loudest_ = -60;
};

template <typename T>
struct Com {  // released on every way out
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
};

class Activation final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        else if (id == __uuidof(IAgileObject)) *out = static_cast<IAgileObject*>(this);
        else { *out = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --refs_;
        if (!left) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
        SetEvent(done);
        return S_OK;
    }

private:
    ~Activation() { CloseHandle(done); }
    std::atomic<ULONG> refs_{1};
};

DWORD FindAudioService() {
    DWORD pid = 0;
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{sizeof(entry)};
    for (BOOL ok = Process32FirstW(all, &entry); ok && !pid; ok = Process32NextW(all, &entry))
        if (_wcsicmp(entry.szExeFile, L"AMPLibraryAgent.exe") == 0) pid = entry.th32ProcessID;
    CloseHandle(all);
    return pid;
}

// Listens to one process until `stop` or an error.
HRESULT Listen(DWORD pid, HANDLE stop) {
    AUDIOCLIENT_ACTIVATION_PARAMS params{AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK};
    params.ProcessLoopbackParams = {pid, PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE};
    PROPVARIANT blob{};
    blob.vt = VT_BLOB;
    blob.blob = {sizeof(params), reinterpret_cast<BYTE*>(&params)};
    Com<Activation> handler{new Activation};
    Com<IActivateAudioInterfaceAsyncOperation> operation;
    HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &blob, handler.p, &operation.p);
    if (FAILED(hr)) return hr;
    const HANDLE activated[] = {stop, handler->done};
    if (WaitForMultipleObjects(2, activated, FALSE, 5000) != WAIT_OBJECT_0 + 1) return E_ABORT;
    Com<IUnknown> unknown;
    HRESULT result = E_FAIL;
    if (FAILED(hr = operation->GetActivateResult(&result, &unknown.p)) || FAILED(hr = result)) return hr;
    Com<IAudioClient> client;
    if (FAILED(hr = unknown->QueryInterface(&client.p))) return hr;
    WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 2, kRate, kRate * 8, 8, 32, 0};
    if (FAILED(hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, &format, nullptr)))
        return hr;
    Com<IAudioCaptureClient> capture;
    if (FAILED(hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&capture.p)))) return hr;
    struct Event { HANDLE h = CreateEventW(nullptr, FALSE, FALSE, nullptr); ~Event() { CloseHandle(h); } } ready;
    if (FAILED(hr = client->SetEventHandle(ready.h)) || FAILED(hr = client->Start())) return hr;
    Write(L"visualizer: listening to process %lu", pid);
    Analyzer analyzer;
    const HANDLE waits[] = {stop, ready.h};
    for (;;) {
        const DWORD woke = WaitForMultipleObjects(2, waits, FALSE, 100);
        if (woke == WAIT_OBJECT_0) break;
        size_t heard = 0;
        UINT32 waiting = 0;
        while (SUCCEEDED(hr = capture->GetNextPacketSize(&waiting)) && waiting) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
            analyzer.Add(flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : reinterpret_cast<const float*>(data), frames);
            heard += frames;
            capture->ReleaseBuffer(frames);
        }
        if (FAILED(hr)) break;
        if (!heard) analyzer.Add(nullptr, kRate / 10);  // paused: nothing arrives, so let the bars fall
        const auto bars = analyzer.Analyze();
        std::lock_guard hold(g.lock);
        g.bars = bars;
    }
    client->Stop();
    return hr;
}

void Run(DWORD wanted, HANDLE stop) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT last = S_OK;
    do {  // the audio service may start later, or restart
        const DWORD pid = wanted ? wanted : FindAudioService();
        const HRESULT hr = pid ? Listen(pid, stop) : S_FALSE;
        if (FAILED(hr) && hr != E_ABORT && hr != last) Write(L"visualizer: listening failed: 0x%08X", static_cast<unsigned>(hr));
        last = hr;
        std::lock_guard hold(g.lock);
        g.bars = {};
    } while (WaitForSingleObject(stop, 2000) == WAIT_TIMEOUT);
    if (SUCCEEDED(com)) CoUninitialize();
}

}  // namespace

namespace ot::viz {

void Start(DWORD pid) {
    if (g.thread.joinable()) return;
    g.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g.stop) g.thread = std::thread(Run, pid, g.stop);
}

void Stop() {
    if (!g.thread.joinable()) return;
    SetEvent(g.stop);
    g.thread.join();
    CloseHandle(g.stop);
    g.stop = nullptr;
    g.bars = {};
}

Bars Read() {
    std::lock_guard hold(g.lock);
    return g.bars;
}

bool SelfCheck() {
    auto loudestBar = [](float hz, float gain) {
        Analyzer a;
        std::vector<float> tone(kFft * 2);
        for (int i = 0; i < kFft; ++i) tone[2 * i] = tone[2 * i + 1] = gain * std::sin(6.2831853f * hz * i / kRate);
        a.Add(tone.data(), kFft);
        const Bars bars = a.Analyze();
        const auto top = std::max_element(bars.begin(), bars.end());
        return *top > 0 ? int(top - bars.begin()) : -1;
    };
    // 40 Hz * 400^(bar/48): 1 kHz is bar 25, 100 Hz bar 7, 10 kHz bar 44; loud or quiet; silence is empty
    return loudestBar(1000, 0.5f) == 25 && loudestBar(1000, 0.01f) == 25 && std::abs(loudestBar(100, 0.5f) - 7) <= 1 &&
           loudestBar(10000, 0.5f) == 44 && loudestBar(1000, 0) == -1;
}

}  // namespace ot::viz

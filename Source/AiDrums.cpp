#include "AiDrums.h"
#include <mutex>
#include <algorithm>
#include <cmath>
#include <thread>
#include "../engine/dsp.h"

#if GRAVITY_HAS_AI
#include <onnxruntime_c_api.h>
#endif

namespace AiDrums {

#if !GRAVITY_HAS_AI

bool runtimeAvailable() { return false; }
Status status() { return Status::NotCompiled; }
juce::String modelFileName() { return "htdemucs_ft_drums.onnx"; }
juce::String missingInfo() { return juce::String::fromUTF8("Este build no trae ONNX Runtime"); }

struct Separator::Impl {};
Separator::Separator() = default;
Separator::~Separator() = default;
std::unique_ptr<Separator> Separator::open(juce::String& err) {
    err = juce::String::fromUTF8("Este build no trae ONNX Runtime");
    return nullptr;
}
std::shared_ptr<Separator> Separator::shared(juce::String& err) { err = juce::String::fromUTF8("Este build no trae ONNX Runtime"); return nullptr; }
bool Separator::separate(const gravity::AudioBuf&, gravity::AudioBuf&, const std::function<bool(float)>&, juce::String& err) {
    err = "separador no abierto";
    return false;
}
bool deBleedAvailable() { return false; }
bool deBleed(gravity::AudioBuf&, juce::String& err) { err = "esta version no incluye el runtime de IA"; return false; }

#else

namespace {

// 100 % local: el plugin nunca descarga nada al usarse. El modelo (MIT, 316 MB) tiene que estar en disco.
const char* kModelName = "htdemucs_ft_drums.onnx";
constexpr int kSeg = 343980;           // muestras por segmento (7.8 s a 44.1 kHz)
constexpr juce::int64 kModelMinBytes = 250LL * 1024 * 1024;   // un archivo mas chico esta incompleto

juce::File pluginDir() {
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
}
juce::File userModelDir() {
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Gravity").getChildFile("models");
}
// Carpetas donde se busca el modelo, en este orden (todas locales)
std::vector<juce::File> modelDirs() {
    return { pluginDir().getParentDirectory().getChildFile("Resources").getChildFile("models"),   // dentro del bundle .vst3
             pluginDir().getChildFile("models"),
             pluginDir(),
             userModelDir(),                                                                      // %APPDATA%\Gravity\models
             juce::File::getSpecialLocation(juce::File::commonApplicationDataDirectory).getChildFile("Gravity").getChildFile("Models") };
}
juce::File findModel(bool* incomplete = nullptr) {
    if (incomplete) *incomplete = false;
    for (const auto& d : modelDirs()) {
        const auto f = d.getChildFile(kModelName);
        if (!f.existsAsFile()) continue;
        if (f.getSize() > kModelMinBytes) return f;
        if (incomplete) *incomplete = true;
    }
    return {};
}
juce::File runtimeDll() { return pluginDir().getChildFile("onnxruntime.dll"); }

// Carga dinamica de onnxruntime.dll por ruta completa (no depende de ninguna copia del sistema).
struct Ort {
    juce::DynamicLibrary lib;
    const OrtApi* api = nullptr;
    bool load(juce::String& err) {
        if (api) return true;
        if (!lib.open(runtimeDll().getFullPathName())) { err = "no pude cargar onnxruntime.dll"; return false; }
        using Fn = const OrtApiBase*(ORT_API_CALL*)();
        auto fn = (Fn)lib.getFunction("OrtGetApiBase");
        if (!fn) { err = "onnxruntime.dll no es valida"; return false; }
        api = fn()->GetApi(ORT_API_VERSION);
        if (!api) { err = "version de onnxruntime incompatible"; return false; }
        return true;
    }
};
Ort& ortInstance() {
    static Ort* ort = new Ort;            // se carga una sola vez por proceso y NO se cierra: sus hilos siguen vivos al descargar el plugin
    return *ort;
}

}  // namespace

bool runtimeAvailable() { return runtimeDll().existsAsFile(); }
juce::String modelFileName() { return kModelName; }

Status status() {
    if (!runtimeDll().existsAsFile()) return Status::NoRuntime;
    {
        juce::DynamicLibrary probe;                                  // la DLL tiene que abrir y ser de onnxruntime
        if (!probe.open(runtimeDll().getFullPathName()) || probe.getFunction("OrtGetApiBase") == nullptr) return Status::NoRuntime;
    }
    return findModel().existsAsFile() ? Status::Ready : Status::NoModel;
}

juce::String missingInfo() {
    switch (status()) {
        case Status::NotCompiled: return juce::String::fromUTF8("Este build no trae ONNX Runtime");
        case Status::NoRuntime:   return juce::String::fromUTF8("Falta onnxruntime.dll junto al plugin");
        case Status::NoModel: {
            bool partial = false;
            findModel(&partial);
            return partial ? juce::String(kModelName) + juce::String::fromUTF8(" está incompleto · vuelve a copiarlo")
                           : juce::String::fromUTF8("Falta ") + kModelName + juce::String::fromUTF8(" en %APPDATA%\\Gravity\\models");
        }
        case Status::Ready: break;
    }
    return {};
}

// ---------------------------------------------------------------- separador: la sesion del modelo se carga UNA vez
struct Separator::Impl {
    std::mutex runMutex;   // dos canciones seguidas no ejecutan el modelo a la vez
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtSessionOptions* opts = nullptr;
    OrtSession* sess = nullptr;
    OrtMemoryInfo* mem = nullptr;
    ~Impl() {
        if (!api) return;
        if (mem) api->ReleaseMemoryInfo(mem);
        if (sess) api->ReleaseSession(sess);
        if (opts) api->ReleaseSessionOptions(opts);
        if (env) api->ReleaseEnv(env);
    }
};

Separator::Separator() : impl(new Impl) {}
Separator::~Separator() = default;

std::shared_ptr<Separator> Separator::shared(juce::String& err) {
    static std::mutex mu;
    static std::shared_ptr<Separator>* inst = new std::shared_ptr<Separator>();   // no se destruye al cerrar: evita cerrar ONNX Runtime durante la descarga de la DLL
    std::lock_guard<std::mutex> lk(mu);
    if (!*inst) {
        std::unique_ptr<Separator> u = open(err);
        if (!u) return nullptr;
        *inst = std::shared_ptr<Separator>(u.release());
    }
    return *inst;
}

std::unique_ptr<Separator> Separator::open(juce::String& err) {
    if (status() != Status::Ready) { err = missingInfo(); return nullptr; }
    const juce::File model = findModel();
    auto& ort = ortInstance();
    if (!ort.load(err)) return nullptr;
    std::unique_ptr<Separator> s(new Separator);
    Impl& m = *s->impl;
    m.api = ort.api;
    auto chk = [&](OrtStatus* st) {
        if (!st) return true;
        err = juce::String::fromUTF8(m.api->GetErrorMessage(st));
        m.api->ReleaseStatus(st);
        return false;
    };
    if (!chk(m.api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "Gravity", &m.env))) return nullptr;
    if (!chk(m.api->CreateSessionOptions(&m.opts))) return nullptr;
    const int hc = (int)std::thread::hardware_concurrency();
    if (!chk(m.api->SetIntraOpNumThreads(m.opts, std::max(2, std::min(16, hc - 1))))) return nullptr;
    if (!chk(m.api->SetSessionGraphOptimizationLevel(m.opts, ORT_ENABLE_ALL))) return nullptr;
#ifdef _WIN32
    if (!chk(m.api->CreateSession(m.env, model.getFullPathName().toWideCharPointer(), m.opts, &m.sess))) return nullptr;
#else
    if (!chk(m.api->CreateSession(m.env, model.getFullPathName().toRawUTF8(), m.opts, &m.sess))) return nullptr;
#endif
    if (!chk(m.api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &m.mem))) return nullptr;
    return s;
}

bool Separator::separate(const gravity::AudioBuf& in, gravity::AudioBuf& drums, const std::function<bool(float)>& progress, juce::String& err) {
    std::lock_guard<std::mutex> runLock(impl->runMutex);
    if (in.size() < 4096 || in.sr != 44100) { err = "audio no valido para la IA"; return false; }
    const OrtApi* api = impl->api;
    OrtSession* sess = impl->sess;
    OrtMemoryInfo* mem = impl->mem;
    auto chk = [&](OrtStatus* s) {
        if (!s) return true;
        err = juce::String::fromUTF8(api->GetErrorMessage(s));
        api->ReleaseStatus(s);
        return false;
    };
    {
        const long N = (long)in.size();
        const int overlap = kSeg / 10;   // 10 % de solape dentro del bloque: empalmes suaves por solape-suma
        const int stride = kSeg - overlap;
        std::vector<float> accL((size_t)N, 0.f), accR((size_t)N, 0.f), wsum((size_t)N, 0.f);
        std::vector<float> win((size_t)kSeg, 1.f);
        for (int i = 0; i < overlap; ++i) {
            const float w = (float)(i + 1) / (float)overlap;
            win[(size_t)i] = w;
            win[(size_t)(kSeg - 1 - i)] = w;
        }
        std::vector<float> inBuf((size_t)2 * kSeg);
        const int64_t shape[3] = {1, 2, kSeg};
        const char* inNames[1] = {"mix"};
        const char* outNames[1] = {"stems"};
        const int nChunks = N <= kSeg ? 1 : (int)((N - kSeg + stride - 1) / stride) + 1;   // un bloque de 7.8 s = una sola pasada
        for (int ch = 0; ch < nChunks; ++ch) {
            const long a = (long)ch * stride;
            const long n = std::min<long>(kSeg, N - a);
            if (n <= 0) break;
            std::fill(inBuf.begin(), inBuf.end(), 0.f);
            for (long i = 0; i < n; ++i) {
                inBuf[(size_t)i] = in.l[(size_t)(a + i)];
                inBuf[(size_t)kSeg + (size_t)i] = in.r[(size_t)(a + i)];
            }
            OrtValue* inVal = nullptr;
            OrtValue* outVal = nullptr;
            if (!chk(api->CreateTensorWithDataAsOrtValue(mem, inBuf.data(), inBuf.size() * sizeof(float), shape, 3, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inVal))) return false;
            const bool run = chk(api->Run(sess, nullptr, inNames, &inVal, 1, outNames, 1, &outVal));
            api->ReleaseValue(inVal);
            if (!run) return false;
            float* data = nullptr;
            bool good = chk(api->GetTensorMutableData(outVal, (void**)&data)) && data != nullptr;
            if (good) {
                OrtTensorTypeAndShapeInfo* info = nullptr;
                size_t cnt = 0;
                if (chk(api->GetTensorTypeAndShape(outVal, &info))) {
                    api->GetTensorShapeElementCount(info, &cnt);
                    api->ReleaseTensorTypeAndShapeInfo(info);
                }
                if (cnt < (size_t)2 * kSeg) { err = "salida inesperada del modelo"; good = false; }
            }
            if (good) {
                // stems[0] = drums: primero el canal izquierdo y luego el derecho, kSeg muestras cada uno
                for (long i = 0; i < n; ++i) {
                    const float w = win[(size_t)i];
                    accL[(size_t)(a + i)] += data[i] * w;
                    accR[(size_t)(a + i)] += data[(size_t)kSeg + (size_t)i] * w;
                    wsum[(size_t)(a + i)] += w;
                }
            }
            api->ReleaseValue(outVal);
            if (!good) return false;
            if (!progress((float)(ch + 1) / (float)nChunks)) { err = "cancelado"; return false; }
        }
        drums.sr = 44100;
        drums.l.resize((size_t)N);
        drums.r.resize((size_t)N);
        for (long i = 0; i < N; ++i) {
            const float w = std::max(wsum[(size_t)i], 1e-8f);
            drums.l[(size_t)i] = accL[(size_t)i] / w;
            drums.r[(size_t)i] = accR[(size_t)i] / w;
        }
    }
    return true;
}


// ---------------------------------------------------------------- Etapa 2: limpieza neuronal por mascara espectral
namespace {
constexpr int kFft = 4096, kHop = 1024, kBins = 2048, kFrames = 512;
const char* kDeBleedName = "gravity_debleed.onnx";

juce::File findDeBleedModel() {
    const juce::File c[3] = {pluginDir().getChildFile(kDeBleedName), userModelDir().getChildFile(kDeBleedName),
                             juce::File::getSpecialLocation(juce::File::commonApplicationDataDirectory).getChildFile("Gravity").getChildFile("Models").getChildFile(kDeBleedName)};
    for (const auto& f : c) if (f.existsAsFile() && f.getSize() > 1024) return f;
    return {};
}

// sesion unica del modelo de limpieza (se crea la primera vez y vive lo que viva el proceso)
struct DeBleedSession {
    OrtEnv* env = nullptr;
    OrtSession* sess = nullptr;
    OrtMemoryInfo* mem = nullptr;
};
}  // namespace

bool deBleedAvailable() { return runtimeAvailable() && findDeBleedModel().existsAsFile(); }

bool deBleed(gravity::AudioBuf& shot, juce::String& err) {
    const auto model = findDeBleedModel();
    if (!runtimeAvailable() || !model.existsAsFile()) { err = "no esta instalado gravity_debleed.onnx"; return false; }
    const long n = (long)shot.size();
    if (n < 512 || shot.sr != 44100) { err = "golpe no valido para la limpieza neuronal"; return false; }
    const long maxLen = (long)kHop * (kFrames - 3);
    if (n > maxLen) { err = "golpe demasiado largo para el modelo"; return false; }

    auto& ort = ortInstance();
    if (!ort.load(err)) return false;
    const OrtApi* api = ort.api;
    static DeBleedSession ds;
    auto chk = [&](OrtStatus* s) {
        if (!s) return true;
        err = juce::String::fromUTF8(api->GetErrorMessage(s));
        api->ReleaseStatus(s);
        return false;
    };
    if (!ds.sess) {
        OrtSessionOptions* opts = nullptr;
        if (!chk(api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "GravityDeBleed", &ds.env))) return false;
        if (!chk(api->CreateSessionOptions(&opts))) return false;
        api->SetIntraOpNumThreads(opts, 2);
#ifdef _WIN32
        const bool okS = chk(api->CreateSession(ds.env, model.getFullPathName().toWideCharPointer(), opts, &ds.sess));
#else
        const bool okS = chk(api->CreateSession(ds.env, model.getFullPathName().toRawUTF8(), opts, &ds.sess));
#endif
        api->ReleaseSessionOptions(opts);
        if (!okS) { ds.sess = nullptr; return false; }
        if (!chk(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &ds.mem))) return false;
    }

    // STFT centrada (relleno por reflexion), ventana Hann periodica
    const int nfr = (int)(n / kHop) + 1;
    const std::vector<float> win = gravity::dsp::hannWindow(kFft);
    gravity::dsp::FFT fft(kFft);
    std::vector<float> mag((size_t)2 * kBins * kFrames, 0.f);
    std::vector<std::vector<gravity::dsp::cpx>> spec(2);   // [canal][frame * (kBins + 1) + bin]
    const std::vector<float>* chans[2] = {&shot.l, &shot.r};
    for (int c = 0; c < 2; ++c) {
        spec[(size_t)c].assign((size_t)nfr * (kBins + 1), gravity::dsp::cpx(0.f, 0.f));
        std::vector<gravity::dsp::cpx> buf((size_t)kFft);
        for (int f = 0; f < nfr; ++f) {
            for (int i = 0; i < kFft; ++i) {
                long j = (long)f * kHop + i - kFft / 2;          // relleno por reflexion en los bordes
                if (j < 0) j = -j;
                if (j >= n) j = 2 * (n - 1) - j;
                j = std::max(0L, std::min(n - 1, j));
                buf[(size_t)i] = gravity::dsp::cpx((*chans[c])[(size_t)j] * win[(size_t)i], 0.f);
            }
            fft.forward(buf.data());
            for (int b = 0; b <= kBins; ++b) {
                spec[(size_t)c][(size_t)f * (kBins + 1) + b] = buf[(size_t)b];
                if (b < kBins && f < kFrames) mag[((size_t)c * kBins + b) * kFrames + f] = std::abs(buf[(size_t)b]);
            }
        }
    }
    // inferencia
    const int64_t shape[4] = {1, 2, kBins, kFrames};
    const char* inNames[1] = {"mag"};
    const char* outNames[1] = {"mask"};
    OrtValue* inVal = nullptr;
    OrtValue* outVal = nullptr;
    if (!chk(api->CreateTensorWithDataAsOrtValue(ds.mem, mag.data(), mag.size() * sizeof(float), shape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inVal))) return false;
    const bool run = chk(api->Run(ds.sess, nullptr, inNames, &inVal, 1, outNames, 1, &outVal));
    api->ReleaseValue(inVal);
    if (!run) return false;
    float* mk = nullptr;
    size_t cnt = 0;
    bool good = chk(api->GetTensorMutableData(outVal, (void**)&mk)) && mk != nullptr;
    if (good) {
        OrtTensorTypeAndShapeInfo* info = nullptr;
        if (chk(api->GetTensorTypeAndShape(outVal, &info))) { api->GetTensorShapeElementCount(info, &cnt); api->ReleaseTensorTypeAndShapeInfo(info); }
        if (cnt < mag.size()) { err = "salida inesperada del modelo de limpieza"; good = false; }
    }
    if (!good) { api->ReleaseValue(outVal); return false; }
    // mascara sobre la STFT original (fase intacta) y sintesis por solape-suma
    gravity::AudioBuf out;
    out.sr = shot.sr;
    out.l.assign((size_t)n, 0.f);
    out.r.assign((size_t)n, 0.f);
    std::vector<float>* oc[2] = {&out.l, &out.r};
    std::vector<float> wsum((size_t)n, 0.f);
    for (int c = 0; c < 2; ++c) {
        std::vector<gravity::dsp::cpx> buf((size_t)kFft);
        for (int f = 0; f < nfr; ++f) {
            for (int b = 0; b <= kBins; ++b) {
                const int mb = std::min(b, kBins - 1);
                float m = (f < kFrames) ? mk[((size_t)c * kBins + mb) * kFrames + f] : 1.f;
                if (!std::isfinite(m)) m = 1.f;
                m = std::max(0.f, std::min(1.f, m));
                buf[(size_t)b] = spec[(size_t)c][(size_t)f * (kBins + 1) + b] * m;
            }
            for (int b = 1; b < kBins; ++b) buf[(size_t)(kFft - b)] = std::conj(buf[(size_t)b]);
            fft.inverse(buf.data());
            for (int i = 0; i < kFft; ++i) {
                const long idx = (long)f * kHop + i - kFft / 2;
                if (idx < 0 || idx >= n) continue;
                (*oc[c])[(size_t)idx] += buf[(size_t)i].real() * win[(size_t)i];
                if (c == 0) wsum[(size_t)idx] += win[(size_t)i] * win[(size_t)i];
            }
        }
    }
    api->ReleaseValue(outVal);
    for (long i = 0; i < n; ++i) {
        const float w = std::max(wsum[(size_t)i], 1e-6f);
        out.l[(size_t)i] /= w;
        out.r[(size_t)i] /= w;
    }
    shot = std::move(out);
    return true;
}

#endif

}  // namespace AiDrums

#include "Demucs.h"

#if REFPRO_HAS_ORT
 #include <onnxruntime_c_api.h>
#endif

namespace
{
    // pad 'reflect' do numpy/torch (sem repetir a borda); basta uma reflexão porque o pad < tamanho
    inline int reflectIndex (int i, int n)
    {
        if (i < 0)  return -i;
        if (i >= n) return 2 * (n - 1) - i;
        return i;
    }

    const std::vector<float>& hannWindow()
    {
        static const std::vector<float> w = []
        {
            std::vector<float> v ((size_t) DemucsModel::nfft);
            for (int n = 0; n < DemucsModel::nfft; ++n)      // periódica, igual a torch.hann_window
                v[(size_t) n] = (float) (0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * n / DemucsModel::nfft));
            return v;
        }();
        return w;
    }

    juce::File findNextToPlugin (const juce::String& name)
    {
        const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);   // num plugin: o próprio .vst3
        const auto dir = exe.getParentDirectory();
        for (auto f : { dir.getChildFile (name),
                        dir.getParentDirectory().getChildFile ("Resources").getChildFile (name) })
            if (f.existsAsFile()) return f;
        return {};
    }
}

//==============================================================================
void DemucsModel::spec (const float* x, int length, std::vector<float>& re, std::vector<float>& im)
{
    const int le  = (length + hop - 1) / hop;
    const int pad = hop / 2 * 3;
    const int n1  = 2 * pad + le * hop;                 // pad (pad, pad + le*hop - length)
    const int n2  = n1 + nfft;                          // + center=True do torch.stft

    std::vector<float> p2 ((size_t) n2);
    for (int i = 0; i < n2; ++i)
    {
        const int j = reflectIndex (i - nfft / 2, n1);
        p2[(size_t) i] = x[reflectIndex (j - pad, length)];
    }

    re.assign ((size_t) bins * (size_t) le, 0.0f);
    im.assign ((size_t) bins * (size_t) le, 0.0f);

    juce::dsp::FFT fft (12);
    std::vector<float> buf ((size_t) nfft * 2);
    const auto& w = hannWindow();
    const float norm = 1.0f / std::sqrt ((float) nfft);  // normalized=True

    for (int k = 0; k < le; ++k)                         // quadros 2 .. 2+le do STFT completo
    {
        const float* src = p2.data() + (size_t) (k + 2) * hop;
        for (int n = 0; n < nfft; ++n) buf[(size_t) n] = src[n] * w[(size_t) n];
        std::fill (buf.begin() + nfft, buf.end(), 0.0f);
        fft.performRealOnlyForwardTransform (buf.data(), true);
        for (int f = 0; f < bins; ++f)
        {
            re[(size_t) f * le + k] = buf[(size_t) (2 * f)]     * norm;
            im[(size_t) f * le + k] = buf[(size_t) (2 * f + 1)] * norm;
        }
    }
}

void DemucsModel::ispec (const float* re, const float* im, int length, float* out)
{
    const int T    = (length + hop - 1) / hop;
    const int nFr  = T + 4;                             // 2 quadros vazios de cada lado
    const int pad  = hop / 2 * 3;
    const int le2  = hop * T + 2 * pad;                 // tamanho pedido ao istft
    juce::ignoreUnused (le2);
    const int olaN = nfft + hop * (nFr - 1);

    std::vector<float> ola ((size_t) olaN, 0.0f), env ((size_t) olaN, 0.0f);
    juce::dsp::FFT fft (12);
    std::vector<float> buf ((size_t) nfft * 2);
    const auto& w = hannWindow();
    const float scale = std::sqrt ((float) nfft);       // normalized=True

    for (int fr = 0; fr < nFr; ++fr)
    {
        const size_t off = (size_t) fr * hop;
        for (int n = 0; n < nfft; ++n) env[off + (size_t) n] += w[(size_t) n] * w[(size_t) n];

        const int k = fr - 2;
        if (k < 0 || k >= T) continue;                  // quadro vazio: só entra no envelope

        std::fill (buf.begin(), buf.end(), 0.0f);
        for (int f = 0; f < bins; ++f)
        {
            buf[(size_t) (2 * f)]     = re[(size_t) f * T + k] * scale;
            buf[(size_t) (2 * f + 1)] = im[(size_t) f * T + k] * scale;
        }
        // bin de Nyquist = 0; a inversa do JUCE usa só as frequências não negativas
        fft.performRealOnlyInverseTransform (buf.data());
        for (int n = 0; n < nfft; ++n) ola[off + (size_t) n] += buf[(size_t) n] * w[(size_t) n];
    }

    for (int i = 0; i < length; ++i)
    {
        const size_t j = (size_t) (nfft / 2 + pad + i);   // center=True, depois o recorte [pad, pad+length)
        jassert ((int) j < olaN && pad + i < le2);
        out[i] = ola[j] / std::max (env[j], 1.0e-11f);
    }
}

//==============================================================================
#if REFPRO_HAS_ORT

struct DemucsModel::Impl
{
    juce::DynamicLibrary lib;
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtSession* session = nullptr;
    OrtMemoryInfo* mem = nullptr;
    bool tried = false, ok = false;
    juce::String status { "AI model not loaded yet" };
    mutable std::mutex lock;

    bool check (OrtStatus* st)
    {
        if (st == nullptr) return true;
        status = "AI error: " + juce::String (api->GetErrorMessage (st));
        api->ReleaseStatus (st);
        return false;
    }

    ~Impl()
    {
        if (api != nullptr)
        {
            if (session != nullptr) api->ReleaseSession (session);
            if (mem != nullptr)     api->ReleaseMemoryInfo (mem);
            if (env != nullptr)     api->ReleaseEnv (env);
        }
        // a DLL fica carregada até o fim do processo (descarregar o ORT no meio da sessão é arriscado)
        lib.close();
    }
};

DemucsModel::DemucsModel() : impl (std::make_unique<Impl>()) {}
DemucsModel::~DemucsModel() = default;

juce::String DemucsModel::getStatus() const
{
    std::lock_guard<std::mutex> g (impl->lock);
    return impl->status;
}

bool DemucsModel::isReady()
{
    std::lock_guard<std::mutex> g (impl->lock);
    if (impl->tried) return impl->ok;
    impl->tried = true;

    const auto dll   = findNextToPlugin ("refpro_onnxruntime.dll");
    const auto model = findNextToPlugin ("htdemucs_3s.onnx");
    if (! dll.existsAsFile())   { impl->status = "AI runtime (refpro_onnxruntime.dll) not found"; return false; }
    if (! model.existsAsFile()) { impl->status = "AI model (htdemucs_3s.onnx) not found"; return false; }
    if (! impl->lib.open (dll.getFullPathName())) { impl->status = "Could not load the AI runtime"; return false; }

    using GetApiBaseFn = const OrtApiBase* (ORT_API_CALL*) ();
    auto getBase = (GetApiBaseFn) impl->lib.getFunction ("OrtGetApiBase");
    const OrtApiBase* base = getBase != nullptr ? getBase() : nullptr;
    impl->api = base != nullptr ? base->GetApi (ORT_API_VERSION) : nullptr;
    if (impl->api == nullptr) { impl->status = "Incompatible AI runtime version"; return false; }
    auto* api = impl->api;

    OrtSessionOptions* so = nullptr;
    bool ok = impl->check (api->CreateEnv (ORT_LOGGING_LEVEL_ERROR, "RefProSilver", &impl->env))
           && impl->check (api->CreateSessionOptions (&so))
           && impl->check (api->SetIntraOpNumThreads (so, 1))            // 1 núcleo: não pesa na mixagem
           && impl->check (api->SetInterOpNumThreads (so, 1))
           && impl->check (api->SetSessionGraphOptimizationLevel (so, ORT_ENABLE_ALL))
           && impl->check (api->AddSessionConfigEntry (so, "session.intra_op.allow_spinning", "0"));
   #if JUCE_WINDOWS
    ok = ok && impl->check (api->CreateSession (impl->env, model.getFullPathName().toWideCharPointer(), so, &impl->session));
   #else
    ok = ok && impl->check (api->CreateSession (impl->env, model.getFullPathName().toRawUTF8(), so, &impl->session));
   #endif
    if (so != nullptr) api->ReleaseSessionOptions (so);
    ok = ok && impl->check (api->CreateCpuMemoryInfo (OrtArenaAllocator, OrtMemTypeDefault, &impl->mem));

    // o modelo tem que ter o mesmo tamanho de janela deste código
    if (ok)
    {
        OrtTypeInfo* ti = nullptr;
        const OrtTensorTypeAndShapeInfo* sh = nullptr;
        size_t nd = 0;
        int64_t dims[3] {};
        ok = impl->check (api->SessionGetInputTypeInfo (impl->session, 0, &ti))
          && impl->check (api->CastTypeInfoToTensorInfo (ti, &sh))
          && impl->check (api->GetDimensionsCount (sh, &nd))
          && nd == 3 && impl->check (api->GetDimensions (sh, dims, 3));
        if (ti != nullptr) api->ReleaseTypeInfo (ti);
        if (ok && dims[2] != segment) { impl->status = "AI model has the wrong window size"; ok = false; }
    }

    impl->ok = ok;
    if (ok) impl->status = "AI vocal detection ready (HTDemucs)";
    return ok;
}

void DemucsModel::cancel (CancelToken& t)
{
    std::lock_guard<std::mutex> g (t.lock);
    t.cancelled = true;
    if (t.runOptions != nullptr && impl->api != nullptr)
        impl->api->RunOptionsSetTerminate ((OrtRunOptions*) t.runOptions);
}

bool DemucsModel::separateVocals (const float* l, const float* r, std::vector<float>& vocL, std::vector<float>& vocR,
                                  CancelToken* token)
{
    if (! isReady()) return false;
    auto* api = impl->api;

    const int L = segment, T = frames, F = bins;
    const size_t planeFT = (size_t) F * (size_t) T;

    std::vector<float> mix ((size_t) 2 * L);
    std::copy (l, l + L, mix.begin());
    std::copy (r, r + L, mix.begin() + L);

    // entrada do ramo espectral: canais = (L re, L im, R re, R im)
    std::vector<float> mag (4 * planeFT), re, im;
    for (int ch = 0; ch < 2; ++ch)
    {
        spec (ch == 0 ? l : r, L, re, im);
        std::copy (re.begin(), re.end(), mag.begin() + (std::ptrdiff_t) ((size_t) (ch * 2)     * planeFT));
        std::copy (im.begin(), im.end(), mag.begin() + (std::ptrdiff_t) ((size_t) (ch * 2 + 1) * planeFT));
    }

    const int64_t mixShape[] = { 1, 2, L };
    const int64_t magShape[] = { 1, 4, F, T };
    OrtValue* inputs[2]  = { nullptr, nullptr };
    OrtValue* outputs[2] = { nullptr, nullptr };
    OrtRunOptions* ro = nullptr;

    auto cleanup = [&]
    {
        for (auto* v : inputs)  if (v != nullptr) api->ReleaseValue (v);
        for (auto* v : outputs) if (v != nullptr) api->ReleaseValue (v);
        if (token != nullptr) { std::lock_guard<std::mutex> g (token->lock); token->runOptions = nullptr; }
        if (ro != nullptr) api->ReleaseRunOptions (ro);
    };

    bool ok = impl->check (api->CreateTensorWithDataAsOrtValue (impl->mem, mix.data(), mix.size() * sizeof (float), mixShape, 3,
                                                                 ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inputs[0]))
           && impl->check (api->CreateTensorWithDataAsOrtValue (impl->mem, mag.data(), mag.size() * sizeof (float), magShape, 4,
                                                                 ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inputs[1]))
           && impl->check (api->CreateRunOptions (&ro));
    if (ok && token != nullptr)
    {
        std::lock_guard<std::mutex> g (token->lock);
        if (token->cancelled) ok = false;
        else token->runOptions = ro;
    }
    if (! ok) { cleanup(); return false; }

    const char* inNames[]  = { "mix", "mag" };
    const char* outNames[] = { "zspec", "xt" };
    ok = impl->check (api->Run (impl->session, ro, inNames, inputs, 2, outNames, 2, outputs));

    float* zspec = nullptr; float* xt = nullptr;
    size_t nz = 0, nx = 0;
    if (ok)
    {
        OrtTensorTypeAndShapeInfo* info = nullptr;
        ok = impl->check (api->GetTensorMutableData (outputs[0], (void**) &zspec))
          && impl->check (api->GetTensorMutableData (outputs[1], (void**) &xt))
          && impl->check (api->GetTensorTypeAndShape (outputs[0], &info))
          && impl->check (api->GetTensorShapeElementCount (info, &nz));
        if (info != nullptr) { api->ReleaseTensorTypeAndShapeInfo (info); info = nullptr; }
        ok = ok && impl->check (api->GetTensorTypeAndShape (outputs[1], &info))
                && impl->check (api->GetTensorShapeElementCount (info, &nx));
        if (info != nullptr) api->ReleaseTensorTypeAndShapeInfo (info);
        ok = ok && nz == (size_t) numSources * 4 * planeFT && nx == (size_t) numSources * 2 * (size_t) L;
    }

    if (ok)
    {
        // fonte = ramo temporal + iSTFT(espectro); zspec: [fonte][canal*2 + re/im][F][T]
        vocL.assign ((size_t) L, 0.0f);
        vocR.assign ((size_t) L, 0.0f);
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* zr = zspec + (size_t) (vocalsIndex * 4 + ch * 2)     * planeFT;
            const float* zi = zspec + (size_t) (vocalsIndex * 4 + ch * 2 + 1) * planeFT;
            auto& dst = ch == 0 ? vocL : vocR;
            ispec (zr, zi, L, dst.data());
            const float* t = xt + (size_t) (vocalsIndex * 2 + ch) * (size_t) L;
            for (int i = 0; i < L; ++i) dst[(size_t) i] += t[i];
        }
    }

    cleanup();
    return ok;
}

#else   // sem os cabeçalhos do ONNX Runtime: só o detector heurístico

struct DemucsModel::Impl {};
DemucsModel::DemucsModel() : impl (std::make_unique<Impl>()) {}
DemucsModel::~DemucsModel() = default;
bool DemucsModel::isReady() { return false; }
juce::String DemucsModel::getStatus() const { return "AI vocal detection not included in this build"; }
void DemucsModel::cancel (CancelToken&) {}
bool DemucsModel::separateVocals (const float*, const float*, std::vector<float>&, std::vector<float>&, CancelToken*) { return false; }

#endif

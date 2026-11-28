#pragma once

#include "Common.h"

// Loudness (ITU-R BS.1770-4 / EBU R128) + correlação estéreo.
//  - Ponderação K: shelf de alta (~+4 dB acima de 1,5 kHz) + passa-altas RLB (~38 Hz),
//    coeficientes calculados para qualquer taxa de amostragem.
//  - Momentary  = 400 ms, Short-term = 3 s (janela deslizante em passos de 100 ms).
//  - Integrated = blocos de 400 ms com 75% de sobreposição, gate absoluto -70 LUFS
//    e gate relativo -10 LU (histograma de 0,1 LU, sem alocação na thread de áudio).
//  - Correlation: E[LR] / sqrt(E[L²]·E[R²]); valor instantâneo (~300 ms) e média da
//    análise inteira (ponderada por energia), de -1 (fase invertida) a +1 (mono).
// Roda na thread de áudio e publica os resultados em atomics.
class LoudnessMeter
{
public:
    static constexpr float silence = -100.0f;   // "sem valor" (abaixo do gate)

    LoudnessMeter() { doReset(); }

    void prepare (double sr)
    {
        sampleRate = sr;
        subLen = juce::jmax (1, (int) std::round (sr * 0.1));
        designKWeighting (sr);
        doReset();
    }

    void requestReset() { resetFlag.store (true); }

    // numChannels = 1 conta só um canal (BS.1770: mono não soma L+R)
    void process (const float* l, const float* r, int n, int numChannels)
    {
        if (resetFlag.exchange (false)) doReset();
        const bool mono = numChannels < 2;

        for (int i = 0; i < n; ++i)
        {
            const float L = l[i], R = mono ? l[i] : r[i];
            const double kl = kL.process (L), kr = mono ? 0.0 : kR.process (R);
            subEnergy += kl * kl + kr * kr;

            subLR += (double) L * R;
            subLL += (double) L * L;
            subRR += (double) R * R;

            if (++subCount >= subLen) finishSubBlock();
        }
    }

    std::atomic<float> momentary { silence }, shortTerm { silence }, integrated { silence };
    std::atomic<float> correlation { 1.0f }, correlationAvg { 1.0f };
    std::atomic<bool>  hasLoudness { false }, hasCorrelation { false };

private:
    // Biquad em double (forma direta II transposta)
    struct Biquad
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        double process (double x)
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
        void reset() { z1 = z2 = 0; }
    };

    struct KFilter
    {
        Biquad shelf, hp;
        double process (float x) { return hp.process (shelf.process ((double) x)); }
        void reset() { shelf.reset(); hp.reset(); }
    };

    void designKWeighting (double fs)
    {
        // Estágio 1: shelf de alta (modelo da cabeça)
        {
            const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
            const double K  = std::tan (juce::MathConstants<double>::pi * f0 / fs);
            const double Vh = std::pow (10.0, G / 20.0);
            const double Vb = std::pow (Vh, 0.4996667741545416);
            const double a0 = 1.0 + K / Q + K * K;
            Biquad b;
            b.b0 = (Vh + Vb * K / Q + K * K) / a0;
            b.b1 = 2.0 * (K * K - Vh) / a0;
            b.b2 = (Vh - Vb * K / Q + K * K) / a0;
            b.a1 = 2.0 * (K * K - 1.0) / a0;
            b.a2 = (1.0 - K / Q + K * K) / a0;
            kL.shelf = kR.shelf = b;
        }
        // Estágio 2: passa-altas RLB
        {
            const double f0 = 38.13547087602444, Q = 0.5003270373238773;
            const double K  = std::tan (juce::MathConstants<double>::pi * f0 / fs);
            const double a0 = 1.0 + K / Q + K * K;
            Biquad b;
            b.b0 = 1.0; b.b1 = -2.0; b.b2 = 1.0;
            b.a1 = 2.0 * (K * K - 1.0) / a0;
            b.a2 = (1.0 - K / Q + K * K) / a0;
            kL.hp = kR.hp = b;
        }
    }

    static float toLufs (double meanEnergy)
    {
        if (meanEnergy <= 1.0e-12) return silence;                 // < -120 LUFS: trata como silêncio
        return (float) (-0.691 + 10.0 * std::log10 (meanEnergy));
    }

    void doReset()
    {
        kL.reset(); kR.reset();
        subEnergy = subLR = subLL = subRR = 0.0;
        subCount = 0;
        ring.fill (0.0); ringPos = 0; ringFilled = 0;
        histCount.fill (0); histEnergy.fill (0.0);
        cLR = cLL = cRR = 0.0; cInit = false;
        aLR = aLL = aRR = 0.0;
        momentary.store (silence); shortTerm.store (silence); integrated.store (silence);
        correlation.store (1.0f); correlationAvg.store (1.0f);
        hasLoudness.store (false); hasCorrelation.store (false);
    }

    void finishSubBlock()
    {
        // ---- loudness
        ring[(size_t) ringPos] = subEnergy / (double) subLen;     // energia média do sub-bloco de 100 ms
        ringPos = (ringPos + 1) % ringSize;
        ringFilled = std::min (ringFilled + 1, ringSize);

        auto meanOfLast = [this] (int count)
        {
            double sum = 0.0;
            for (int k = 1; k <= count; ++k) sum += ring[(size_t) ((ringPos - k + ringSize) % ringSize)];
            return sum / (double) count;
        };

        if (ringFilled >= 4)
        {
            const double blockE = meanOfLast (4);                  // bloco de 400 ms (passo de 100 ms = 75% de sobreposição)
            const float  mLufs  = toLufs (blockE);
            momentary.store (mLufs);
            shortTerm.store (toLufs (meanOfLast (std::min (ringFilled, 30))));

            if (mLufs >= histMin)                                  // gate absoluto -70 LUFS
            {
                const int bin = juce::jlimit (0, histBins - 1, (int) ((mLufs - histMin) / histStep));
                ++histCount[(size_t) bin];
                histEnergy[(size_t) bin] += blockE;
                updateIntegrated();
                hasLoudness.store (true);
            }
        }

        // ---- correlação
        const double e = subLL + subRR;
        if (e > 1.0e-7 * (double) subLen)                          // ~ -70 dBFS: abaixo disso mantém o último valor
        {
            const double a = cInit ? 1.0 - std::exp (-0.1 / 0.3) : 1.0;
            cLR += a * (subLR - cLR); cLL += a * (subLL - cLL); cRR += a * (subRR - cRR);
            cInit = true;
            correlation.store (corr (cLR, cLL, cRR));

            aLR += subLR; aLL += subLL; aRR += subRR;
            correlationAvg.store (corr (aLR, aLL, aRR));
            hasCorrelation.store (true);
        }

        subEnergy = subLR = subLL = subRR = 0.0;
        subCount = 0;
    }

    static float corr (double lr, double ll, double rr)
    {
        const double d = std::sqrt (ll * rr);
        if (d < 1.0e-20) return 1.0f;                              // um lado mudo: trata como mono
        return (float) juce::jlimit (-1.0, 1.0, lr / d);
    }

    void updateIntegrated()
    {
        double e = 0.0; long long c = 0;
        for (int b = 0; b < histBins; ++b) { e += histEnergy[(size_t) b]; c += histCount[(size_t) b]; }
        if (c == 0) { integrated.store (silence); return; }

        const float rel = toLufs (e / (double) c) - 10.0f;         // gate relativo
        const int b0 = juce::jlimit (0, histBins - 1, (int) std::ceil ((rel - histMin) / histStep));
        double e2 = 0.0; long long c2 = 0;
        for (int b = b0; b < histBins; ++b) { e2 += histEnergy[(size_t) b]; c2 += histCount[(size_t) b]; }
        integrated.store (c2 > 0 ? toLufs (e2 / (double) c2) : silence);
    }

    static constexpr int   ringSize = 30;                          // 30 x 100 ms = 3 s
    static constexpr float histMin  = -70.0f, histStep = 0.1f;
    static constexpr int   histBins = 800;                         // -70 .. +10 LUFS

    double sampleRate = 44100.0;
    int subLen = 4410, subCount = 0;
    KFilter kL, kR;
    double subEnergy = 0, subLR = 0, subLL = 0, subRR = 0;
    std::array<double, ringSize> ring {};
    int ringPos = 0, ringFilled = 0;
    std::array<long long, histBins> histCount {};
    std::array<double, histBins> histEnergy {};
    double cLR = 0, cLL = 0, cRR = 0, aLR = 0, aLL = 0, aRR = 0;
    bool cInit = false;
    std::atomic<bool> resetFlag { false };
};

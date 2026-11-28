#pragma once

#include "Common.h"

// Uma curva de referência (alvo). 'centre' está normalizada (média = 0 dB) e
// 'tol' é a meia-largura da faixa verde/azul em cada banda.
struct TargetData
{
    juce::String name { "All-Purpose" };
    std::array<float, rp::numBands> centre {};
    std::array<float, rp::numBands> tol {};
    float psr     = 11.0f;   // alvo do medidor Dynamics (pico - RMS de curto prazo, dB)
    float widthDb = -8.0f;   // alvo do Stereo Width (energia Side / Mid, dB)
    float vocalDb = -6.0f;   // alvo do Vocal Balance (voz / resto da mix, dB)
    bool  builtIn = true;
};

namespace Targets
{
    struct Pt { float f, db, tol; };

    inline void normalise (std::array<float, rp::numBands>& a)
    {
        float m = 0.0f;
        for (auto v : a) m += v;
        m /= (float) a.size();
        for (auto& v : a) v -= m;
    }

    inline void smooth (std::array<float, rp::numBands>& a, int radius, int passes)
    {
        for (int p = 0; p < passes; ++p)
        {
            auto src = a;
            for (int i = 0; i < rp::numBands; ++i)
            {
                float sum = 0.0f; int cnt = 0;
                for (int k = std::max (0, i - radius); k <= std::min (rp::numBands - 1, i + radius); ++k)
                { sum += src[(size_t) k]; ++cnt; }
                a[(size_t) i] = sum / (float) cnt;
            }
        }
    }

    // -----------------------------------------------------------------------
    //  All-Purpose
    //  Curva ORIGINAL desta implementação, desenhada a partir da forma geral
    //  mostrada no Tonal Balance Control 3 (graves elevados, queda suave e
    //  contínua para os agudos). NÃO são dados da iZotope.
    //  Ajuste os pontos abaixo (freq Hz, nível dB, tolerância dB) à vontade.
    // -----------------------------------------------------------------------
    inline TargetData makeAllPurpose()
    {
        static const Pt pts[] = {
            {    20.f,  1.0f, 2.6f }, {    30.f,  2.4f, 2.4f }, {    50.f,  3.2f, 2.0f },
            {    80.f,  3.2f, 1.8f }, {   120.f,  2.8f, 1.5f }, {   200.f,  1.8f, 1.3f },
            {   350.f,  0.9f, 1.1f }, {   600.f,  0.2f, 1.0f }, {  1000.f, -0.6f, 1.0f },
            {  1600.f, -1.4f, 1.0f }, {  2500.f, -2.2f, 1.1f }, {  4000.f, -3.2f, 1.3f },
            {  6000.f, -4.2f, 1.5f }, {  8000.f, -5.2f, 1.8f }, { 12000.f, -7.0f, 2.2f },
            { 16000.f, -9.0f, 2.8f }, { 20000.f, -11.0f, 3.4f }, { 24000.f, -13.0f, 3.8f }
        };
        constexpr int n = (int) (sizeof (pts) / sizeof (pts[0]));

        TargetData t;
        t.name = "All-Purpose";
        t.psr = 11.0f;
        t.widthDb = -8.0f;
        t.vocalDb = -6.0f;
        t.builtIn = true;

        for (int i = 0; i < rp::numBands; ++i)
        {
            const float f = rp::bandFreq (i);
            int k = 0;
            while (k < n - 2 && f > pts[k + 1].f) ++k;
            const float x0 = std::log (pts[k].f), x1 = std::log (pts[k + 1].f);
            const float u = juce::jlimit (0.0f, 1.0f, (std::log (f) - x0) / (x1 - x0));
            t.centre[(size_t) i] = pts[k].db  + u * (pts[k + 1].db  - pts[k].db);
            t.tol[(size_t) i]    = pts[k].tol + u * (pts[k + 1].tol - pts[k].tol);
        }

        smooth (t.centre, 3, 2);
        smooth (t.tol, 3, 2);
        normalise (t.centre);
        return t;
    }

    // -----------------------------------------------------------------------
    //  Importação de alvos no formato JSON do Tonal Balance Control (iZotope)
    //  Lê o arquivo que o PRÓPRIO usuário tem instalado; nenhuma curva da
    //  iZotope é embutida no plugin.
    //
    //  O arquivo traz um espectro por bin de FFT (frequencies_hz, espaçamento
    //  linear) com a faixa low/high_normalized_mag_dB. Os valores são densidade
    //  espectral, então cada banda do RefPro é integrada exatamente como o
    //  TonalAnalyzer faz (média dos bins em 1/3 de oitava x largura da banda) e
    //  depois suavizada igual ao analisador. Assim o alvo importado fica na
    //  mesma escala das curvas medidas/capturadas pelo plugin.
    //  Existem duas variantes do arquivo: listas simples e objetos
    //  {"Type": ..., "Value": ...}; as duas são aceitas.
    // -----------------------------------------------------------------------
    namespace tbc
    {
        inline juce::var unwrap (const juce::var& v)
        {
            if (auto* o = v.getDynamicObject())
                if (o->hasProperty ("Value"))
                    return o->getProperty ("Value");
            return v;
        }

        inline bool readArray (const juce::var& root, const char* key, std::vector<float>& out)
        {
            out.clear();
            const auto a = unwrap (root.getProperty (key, juce::var()));
            if (! a.isArray()) return false;
            out.reserve ((size_t) a.size());
            for (const auto& e : *a.getArray())
            {
                const auto x = unwrap (e);
                if (! (x.isDouble() || x.isInt() || x.isInt64())) return false;
                const float f = (float) (double) x;
                out.push_back (std::isfinite (f) ? f : -200.0f);
            }
            return true;
        }

        // espectro por bin (dB, densidade) -> potência por banda do RefPro (dB)
        inline std::array<float, rp::numBands> binsToBands (float binHz, const std::vector<float>& db)
        {
            const int maxBin = (int) db.size() - 1;
            auto power = [&] (int k) { return std::pow (10.0f, db[(size_t) juce::jlimit (0, maxBin, k)] / 10.0f); };

            std::array<float, rp::numBands> out {};
            for (int i = 0; i < rp::numBands; ++i)
            {
                const float fc = rp::bandFreq (i);
                const float lo = fc * 0.890899f / binHz;                                // 2^(-1/6)
                const float hi = std::min (fc * 1.122462f / binHz, (float) maxBin);     // 2^(+1/6)

                if (lo >= (float) maxBin - 1.0f)      // acima da faixa do arquivo: repete a última banda válida
                {
                    out[(size_t) i] = i > 0 ? out[(size_t) i - 1] : -200.0f;
                    continue;
                }

                const float wid = hi - lo;
                float density;
                if (wid < 1.0f)
                {
                    const float b  = std::min (fc / binHz, (float) maxBin - 1.0f);
                    const int   i0 = (int) b;
                    const float fr = b - (float) i0;
                    density = power (i0) * (1.0f - fr) + power (i0 + 1) * fr;
                }
                else
                {
                    const int k0 = (int) std::ceil (lo), k1 = (int) std::floor (hi);
                    float sum = 0.0f; int cnt = 0;
                    for (int k = k0; k <= k1; ++k) { sum += power (k); ++cnt; }
                    density = cnt > 0 ? sum / (float) cnt : power ((int) lo);
                }
                out[(size_t) i] = 10.0f * std::log10 (density * wid * binHz + 1.0e-30f);
            }
            smooth (out, 2, 1);   // mesma suavização (5 bandas) do TonalAnalyzer::publish
            return out;
        }
    }

    // Devolve false se 'root' não for um alvo do Tonal Balance Control.
    inline bool fromTonalBalanceJson (const juce::var& root, TargetData& t)
    {
        std::vector<float> f, mid, lo, hi;
        if (! root.isObject() || ! tbc::readArray (root, "frequencies_hz", f) || f.size() < 64)
            return false;

        const float binHz = f[1] - f[0];
        if (f[0] != 0.0f || binHz <= 0.0f
            || std::abs (f.back() - binHz * (float) (f.size() - 1)) > binHz * 0.5f)   // precisa ser espaçamento linear
            return false;

        const bool hasRange = tbc::readArray (root, "low_normalized_mag_dB", lo)  && lo.size() == f.size()
                           && tbc::readArray (root, "high_normalized_mag_dB", hi) && hi.size() == f.size();
        const bool hasMid   = tbc::readArray (root, "normalized_mag_dB", mid) && mid.size() == f.size();
        if (! hasRange && ! hasMid) return false;

        if (hasRange)
        {
            // centro e meia-largura da faixa do TBC -> a faixa verde do RefPro cobre a mesma região
            const auto l = tbc::binsToBands (binHz, lo), h = tbc::binsToBands (binHz, hi);
            for (size_t i = 0; i < (size_t) rp::numBands; ++i)
            {
                t.centre[i] = 0.5f * (l[i] + h[i]);
                t.tol[i]    = juce::jlimit (1.0f, 6.0f, 0.5f * (h[i] - l[i]));
            }
        }
        else
        {
            t.centre = tbc::binsToBands (binHz, mid);
            t.tol.fill (1.5f);
        }

        normalise (t.centre);
        t.psr     = 11.0f;    // o arquivo não traz Dynamics / Width / Vocal: usa os padrões
        t.widthDb = -8.0f;
        t.vocalDb = -6.0f;
        t.builtIn = false;
        return true;
    }
}

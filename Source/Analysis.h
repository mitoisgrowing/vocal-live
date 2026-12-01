// Included from Host.h. Measurements of the master, computed on the message thread from a lock-free tap.
#pragma once

struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    float run (float x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return (float) y; }
};

class Analysis
{
public:
    void prepare (double rate)
    {
        sr = rate > 0 ? rate : 48000;
        hop = jmax (1, (int) (sr * 0.1));
        // ITU-R BS.1770 K-weighting: high shelf (head) + high pass (RLB), designed for this sample rate
        for (int c = 0; c < 2; ++c)
        {
            const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
            const double A = std::pow (10.0, G / 40.0), w = MathConstants<double>::twoPi * f0 / sr, cs = std::cos (w), al = std::sin (w) / (2 * Q), sA = std::sqrt (A);
            const double a0 = (A + 1) - (A - 1) * cs + 2 * sA * al;
            shelf[c] = { A * ((A + 1) + (A - 1) * cs + 2 * sA * al) / a0, -2 * A * ((A - 1) + (A + 1) * cs) / a0, A * ((A + 1) + (A - 1) * cs - 2 * sA * al) / a0,
                         2 * ((A - 1) - (A + 1) * cs) / a0, ((A + 1) - (A - 1) * cs - 2 * sA * al) / a0 };
            const double f1 = 38.13547087602444, Q1 = 0.5003270373238773, w1 = MathConstants<double>::twoPi * f1 / sr, c1 = std::cos (w1), al1 = std::sin (w1) / (2 * Q1), b0 = 1 + al1;
            hp[c] = { (1 + c1) / 2 / b0, -(1 + c1) / b0, (1 + c1) / 2 / b0, -2 * c1 / b0, (1 - al1) / b0 };
        }
        reset();
    }

    void reset()
    {
        chunks.clear(); blocks.clear(); acc = 0; accN = 0; clips = 0;
        for (auto* f : { &shelf[0], &shelf[1], &hp[0], &hp[1] }) f->z1 = f->z2 = 0;
    }

    var process (AnalyzerTap& tap)
    {
        const int n = tap.pull (buf);
        float pk[2] = { 0, 0 };
        double sq[2] = { 0, 0 }, lr = 0, ms = 0, ss = 0;
        auto* L = buf.getReadPointer (0); auto* R = buf.getReadPointer (1);
        for (int i = 0; i < n; ++i)
        {
            const float l = L[i], r = R[i];
            pk[0] = jmax (pk[0], std::abs (l)); pk[1] = jmax (pk[1], std::abs (r));
            if (std::abs (l) >= 0.999f || std::abs (r) >= 0.999f) ++clips;
            sq[0] += l * l; sq[1] += r * r; lr += l * r;
            const float m = (l + r) * 0.70710678f, s = (l - r) * 0.70710678f;
            ms += m * m; ss += s * s;
            const float kl = hp[0].run (shelf[0].run (l)), kr = hp[1].run (shelf[1].run (r));
            acc += (double) kl * kl + (double) kr * kr;
            if (++accN == hop) addChunk();
            fftRing[(size_t) (ringPos & (fftSize - 1))] = (l + r) * 0.5f;
            scopeM[(size_t) (ringPos & (scopeSize - 1))] = m; scopeS[(size_t) (ringPos & (scopeSize - 1))] = s;
            ++ringPos;
        }
        if (n > 0)
        {
            const double denom = std::sqrt (sq[0] * sq[1]);
            corr = corr * 0.6 + 0.4 * (denom > 1e-12 ? lr / denom : 1.0);  // smoothed so the needle is readable
            width = width * 0.6 + 0.4 * (ms + ss > 1e-12 ? ss / (ms + ss) : 0.0);
            for (int c = 0; c < 2; ++c) { peakDb[c] = Decibels::gainToDecibels (pk[c], -90.0f); rmsDb[c] = Decibels::gainToDecibels ((float) std::sqrt (sq[c] / n), -90.0f); }
        }
        Array<var> spec, scope;
        spectrum (spec);
        for (int i = 0; i < 256; ++i)
        {
            const auto k = (size_t) ((ringPos - scopeSize + i * (scopeSize / 256)) & (scopeSize - 1));
            scope.add (std::round (scopeS[k] * 1000) / 1000); scope.add (std::round (scopeM[k] * 1000) / 1000);
        }
        return obj ({ { "spec", spec }, { "scope", scope }, { "lufsM", loud (4) }, { "lufsS", loud (30) }, { "lufsI", integrated() },
                      { "peak", Array<var> { peakDb[0], peakDb[1] } }, { "rms", Array<var> { rmsDb[0], rmsDb[1] } },
                      { "corr", corr }, { "width", width }, { "clips", clips } });
    }

private:
    static constexpr int fftOrder = 12, fftSize = 1 << fftOrder, scopeSize = 1024, bands = 160;
    double sr = 48000, acc = 0, corr = 1, width = 0;
    int hop = 4800, accN = 0, clips = 0;
    int64 ringPos = 0;
    float peakDb[2] { -90, -90 }, rmsDb[2] { -90, -90 };
    Biquad shelf[2], hp[2];
    std::deque<double> chunks;   // mean square of each 100 ms, K-weighted
    std::vector<double> blocks;  // 400 ms blocks (75 % overlap) above the absolute gate
    AudioBuffer<float> buf { 2, 1 << 16 };
    std::array<float, fftSize> fftRing {};
    std::array<float, scopeSize> scopeM {}, scopeS {};
    std::vector<float> fftData = std::vector<float> (fftSize * 2);
    dsp::FFT fft { fftOrder };
    dsp::WindowingFunction<float> window { (size_t) fftSize, dsp::WindowingFunction<float>::hann };

    static double toLufs (double meanSquare) { return meanSquare > 0 ? -0.691 + 10.0 * std::log10 (meanSquare) : -90.0; }

    void addChunk()
    {
        chunks.push_back (acc / hop); acc = 0; accN = 0;
        while (chunks.size() > 30) chunks.pop_front();
        if (chunks.size() >= 4)
        {
            double m = 0;
            for (size_t i = chunks.size() - 4; i < chunks.size(); ++i) m += chunks[i];
            m /= 4;
            if (toLufs (m) > -70.0 && blocks.size() < 200000) blocks.push_back (m);
        }
    }

    double loud (size_t count) const
    {
        if (chunks.size() < jmin (count, (size_t) 4)) return -90.0;
        const size_t k = jmin (count, chunks.size());
        double m = 0;
        for (size_t i = chunks.size() - k; i < chunks.size(); ++i) m += chunks[i];
        return std::round (toLufs (m / (double) k) * 10) / 10;
    }

    double integrated() const
    {
        if (blocks.empty()) return -90.0;
        double sum = 0;
        for (auto b : blocks) sum += b;
        const double gate = toLufs (sum / (double) blocks.size()) - 10.0;  // relative gate
        double s2 = 0; int n2 = 0;
        for (auto b : blocks) if (toLufs (b) > gate) { s2 += b; ++n2; }
        return n2 ? std::round (toLufs (s2 / n2) * 10) / 10 : -90.0;
    }

    void spectrum (Array<var>& out)
    {
        for (int i = 0; i < fftSize; ++i) fftData[(size_t) i] = fftRing[(size_t) ((ringPos + i) & (fftSize - 1))];
        std::fill (fftData.begin() + fftSize, fftData.end(), 0.0f);
        window.multiplyWithWindowingTable (fftData.data(), (size_t) fftSize);
        fft.performFrequencyOnlyForwardTransform (fftData.data());
        const double norm = fftSize / 4.0, fmin = 20.0, fmax = jmin (20000.0, sr / 2);
        for (int b = 0; b < bands; ++b)
        {
            const double f0 = fmin * std::pow (fmax / fmin, (double) b / bands), f1 = fmin * std::pow (fmax / fmin, (double) (b + 1) / bands);
            const int k0 = jlimit (1, fftSize / 2 - 1, (int) (f0 / sr * fftSize)), k1 = jlimit (k0, fftSize / 2 - 1, (int) (f1 / sr * fftSize));
            float mx = 0;
            for (int k = k0; k <= k1; ++k) mx = jmax (mx, fftData[(size_t) k]);
            out.add (std::round (jlimit (-100.0, 6.0, 20.0 * std::log10 (mx / norm + 1e-9)) * 10) / 10);
        }
    }
};

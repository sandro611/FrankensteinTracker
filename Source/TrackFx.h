#pragma once

//  TrackFx.h
//
//  A graphic EQ followed by a multiband compressor, one set per track. It is separate
//  from the sample engine in TrackerEngine.h: the engine makes a track's sound, this
//  shapes it afterwards. Every track has its own TrackFxSettings, nothing is shared.
//
//  Like the engine it uses no JUCE types, so it is tested on its own (Tests/fx_test.cpp).
//
//  EQ: eight bands. The first is a low shelf, the last a high shelf, the six between are
//  peaking bands. Each has a frequency, a gain and a Q.
//
//  Compressor: four bands split by three Linkwitz-Riley (4th order) crossovers. Their
//  outputs add back up to the original (the earlier bands are run through matching
//  all-pass filters so the phase lines up). Each band compresses on its own, with the
//  left and right channels linked so the stereo image does not move.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <locale>
#include <sstream>
#include <string>

namespace fx
{
constexpr int kEqBands = 8;
constexpr int kCompBands = 4;
constexpr int kCrossovers = kCompBands - 1;

constexpr float kMinFreq = 20.0f;
constexpr float kMaxFreq = 20000.0f;
constexpr float kMaxEqGain = 18.0f;

enum class BandType { LowShelf, Peak, HighShelf };

inline BandType eqBandType(int band)
{
    return band == 0 ? BandType::LowShelf : (band == kEqBands - 1 ? BandType::HighShelf : BandType::Peak);
}

struct EqBand
{
    float freq = 1000.0f;
    float gain = 0.0f;      // dB
    float q = 1.0f;
};

struct CompBand
{
    float threshold = -20.0f;   // dB
    float ratio = 2.0f;         // x:1
    float attack = 10.0f;       // ms
    float release = 120.0f;     // ms
    float makeup = 0.0f;        // dB
    bool bypass = false;
};

struct TrackFxSettings
{
    bool eqOn = true;
    bool compOn = false;
    std::array<EqBand, kEqBands> eq;
    std::array<float, kCrossovers> crossover { 120.0f, 1000.0f, 6000.0f };
    std::array<CompBand, kCompBands> comp;

    TrackFxSettings() { resetEq(); }

    void resetEq()
    {
        const std::array<float, kEqBands> freqs { 60.0f, 150.0f, 350.0f, 800.0f, 1800.0f, 4000.0f, 8000.0f, 12000.0f };
        for (int i = 0; i < kEqBands; ++i)
        {
            eq[static_cast<size_t>(i)].freq = freqs[static_cast<size_t>(i)];
            eq[static_cast<size_t>(i)].gain = 0.0f;
            eq[static_cast<size_t>(i)].q = eqBandType(i) == BandType::Peak ? 1.0f : 0.707f;
        }
    }

    void resetComp()
    {
        compOn = false;
        crossover = { 120.0f, 1000.0f, 6000.0f };
        for (auto& band : comp)
            band = CompBand();
    }

    //  Anything the EQ would actually change?
    bool eqActive() const
    {
        if (!eqOn)
            return false;
        for (const auto& band : eq)
            if (std::fabs(band.gain) >= 0.05f)
                return true;
        return false;
    }

    bool compActive() const { return compOn; }

    //  Puts every value inside its allowed range.
    void sanitize()
    {
        for (auto& band : eq)
        {
            band.freq = std::clamp(band.freq, kMinFreq, kMaxFreq);
            band.gain = std::clamp(band.gain, -kMaxEqGain, kMaxEqGain);
            band.q = std::clamp(band.q, 0.2f, 10.0f);
        }

        float previous = kMinFreq;
        for (auto& f : crossover)
        {
            f = std::clamp(f, std::max(40.0f, previous * 1.2f), 18000.0f);
            previous = f;
        }

        for (auto& band : comp)
        {
            band.threshold = std::clamp(band.threshold, -60.0f, 0.0f);
            band.ratio = std::clamp(band.ratio, 1.0f, 20.0f);
            band.attack = std::clamp(band.attack, 0.5f, 300.0f);
            band.release = std::clamp(band.release, 5.0f, 2000.0f);
            band.makeup = std::clamp(band.makeup, -12.0f, 24.0f);
        }
    }
};

//  ---- Saving -----------------------------------------------------------------------------
//  One line of text per track. The locale is fixed so a decimal comma can never creep in.

inline std::string toString(const TrackFxSettings& s)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "1 " << (s.eqOn ? 1 : 0) << ' ' << (s.compOn ? 1 : 0);
    for (const auto& b : s.eq)
        out << ' ' << b.freq << ' ' << b.gain << ' ' << b.q;
    for (const auto f : s.crossover)
        out << ' ' << f;
    for (const auto& b : s.comp)
        out << ' ' << b.threshold << ' ' << b.ratio << ' ' << b.attack << ' ' << b.release << ' ' << b.makeup << ' ' << (b.bypass ? 1 : 0);
    return out.str();
}

inline bool fromString(const std::string& text, TrackFxSettings& s)
{
    std::istringstream in(text);
    in.imbue(std::locale::classic());

    int version = 0, eqOn = 0, compOn = 0;
    if (!(in >> version >> eqOn >> compOn) || version != 1)
        return false;

    TrackFxSettings loaded;
    loaded.eqOn = eqOn != 0;
    loaded.compOn = compOn != 0;
    for (auto& b : loaded.eq)
        if (!(in >> b.freq >> b.gain >> b.q))
            return false;
    for (auto& f : loaded.crossover)
        if (!(in >> f))
            return false;
    for (auto& b : loaded.comp)
    {
        int bypass = 0;
        if (!(in >> b.threshold >> b.ratio >> b.attack >> b.release >> b.makeup >> bypass))
            return false;
        b.bypass = bypass != 0;
    }

    loaded.sanitize();
    s = loaded;
    return true;
}

//  ---- Filters (RBJ cookbook) ---------------------------------------------------------------

struct BiquadCoeffs
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
};

namespace detail
{
inline BiquadCoeffs normalise(double b0, double b1, double b2, double a0, double a1, double a2)
{
    return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

inline double clampFreq(double sampleRate, double f)
{
    return std::clamp(f, 5.0, sampleRate * 0.45);
}
}

inline BiquadCoeffs makePeak(double sampleRate, double freq, double gainDb, double q)
{
    const double w0 = 6.283185307179586 * detail::clampFreq(sampleRate, freq) / sampleRate;
    const double A = std::pow(10.0, gainDb / 40.0);
    const double alpha = std::sin(w0) / (2.0 * q);
    const double c = std::cos(w0);
    return detail::normalise(1.0 + alpha * A, -2.0 * c, 1.0 - alpha * A, 1.0 + alpha / A, -2.0 * c, 1.0 - alpha / A);
}

inline BiquadCoeffs makeLowShelf(double sampleRate, double freq, double gainDb, double q)
{
    const double w0 = 6.283185307179586 * detail::clampFreq(sampleRate, freq) / sampleRate;
    const double A = std::pow(10.0, gainDb / 40.0);
    const double alpha = std::sin(w0) / (2.0 * q);
    const double c = std::cos(w0);
    const double t = 2.0 * std::sqrt(A) * alpha;
    return detail::normalise(A * ((A + 1.0) - (A - 1.0) * c + t),
                             2.0 * A * ((A - 1.0) - (A + 1.0) * c),
                             A * ((A + 1.0) - (A - 1.0) * c - t),
                             (A + 1.0) + (A - 1.0) * c + t,
                             -2.0 * ((A - 1.0) + (A + 1.0) * c),
                             (A + 1.0) + (A - 1.0) * c - t);
}

inline BiquadCoeffs makeHighShelf(double sampleRate, double freq, double gainDb, double q)
{
    const double w0 = 6.283185307179586 * detail::clampFreq(sampleRate, freq) / sampleRate;
    const double A = std::pow(10.0, gainDb / 40.0);
    const double alpha = std::sin(w0) / (2.0 * q);
    const double c = std::cos(w0);
    const double t = 2.0 * std::sqrt(A) * alpha;
    return detail::normalise(A * ((A + 1.0) + (A - 1.0) * c + t),
                             -2.0 * A * ((A - 1.0) + (A + 1.0) * c),
                             A * ((A + 1.0) + (A - 1.0) * c - t),
                             (A + 1.0) - (A - 1.0) * c + t,
                             2.0 * ((A - 1.0) - (A + 1.0) * c),
                             (A + 1.0) - (A - 1.0) * c - t);
}

inline BiquadCoeffs makeLowPass(double sampleRate, double freq, double q)
{
    const double w0 = 6.283185307179586 * detail::clampFreq(sampleRate, freq) / sampleRate;
    const double alpha = std::sin(w0) / (2.0 * q);
    const double c = std::cos(w0);
    return detail::normalise((1.0 - c) * 0.5, 1.0 - c, (1.0 - c) * 0.5, 1.0 + alpha, -2.0 * c, 1.0 - alpha);
}

inline BiquadCoeffs makeHighPass(double sampleRate, double freq, double q)
{
    const double w0 = 6.283185307179586 * detail::clampFreq(sampleRate, freq) / sampleRate;
    const double alpha = std::sin(w0) / (2.0 * q);
    const double c = std::cos(w0);
    return detail::normalise((1.0 + c) * 0.5, -(1.0 + c), (1.0 + c) * 0.5, 1.0 + alpha, -2.0 * c, 1.0 - alpha);
}

inline BiquadCoeffs makeAllPass(double sampleRate, double freq, double q)
{
    const double w0 = 6.283185307179586 * detail::clampFreq(sampleRate, freq) / sampleRate;
    const double alpha = std::sin(w0) / (2.0 * q);
    const double c = std::cos(w0);
    return detail::normalise(1.0 - alpha, -2.0 * c, 1.0 + alpha, 1.0 + alpha, -2.0 * c, 1.0 - alpha);
}

inline BiquadCoeffs makeEqBand(int band, const EqBand& b, double sampleRate)
{
    switch (eqBandType(band))
    {
        case BandType::LowShelf:  return makeLowShelf(sampleRate, b.freq, b.gain, b.q);
        case BandType::HighShelf: return makeHighShelf(sampleRate, b.freq, b.gain, b.q);
        default:                  return makePeak(sampleRate, b.freq, b.gain, b.q);
    }
}

//  Magnitude of a biquad at a frequency, in dB. The editor draws the EQ curve with this.
inline double magnitudeDb(const BiquadCoeffs& c, double sampleRate, double freq)
{
    const double w = 6.283185307179586 * freq / sampleRate;
    const double cw = std::cos(w), c2w = std::cos(2.0 * w);
    const double num = c.b0 * c.b0 + c.b1 * c.b1 + c.b2 * c.b2 + 2.0 * (c.b0 * c.b1 + c.b1 * c.b2) * cw + 2.0 * c.b0 * c.b2 * c2w;
    const double den = 1.0 + c.a1 * c.a1 + c.a2 * c.a2 + 2.0 * (c.a1 + c.a1 * c.a2) * cw + 2.0 * c.a2 * c2w;
    return 10.0 * std::log10(std::max(1.0e-20, num / std::max(1.0e-20, den)));
}

//  Response of the whole EQ at a frequency, in dB.
inline double eqResponseDb(const TrackFxSettings& s, double sampleRate, double freq)
{
    double total = 0.0;
    for (int i = 0; i < kEqBands; ++i)
        if (std::fabs(s.eq[static_cast<size_t>(i)].gain) >= 0.05f)
            total += magnitudeDb(makeEqBand(i, s.eq[static_cast<size_t>(i)], sampleRate), sampleRate, freq);
    return total;
}

//  Direct form II transposed, in double so the low crossover stays clean.
struct Biquad
{
    BiquadCoeffs c;
    double z1 = 0.0, z2 = 0.0;

    float process(float x)
    {
        const double in = x;
        const double y = c.b0 * in + z1;
        z1 = c.b1 * in - c.a1 * y + z2;
        z2 = c.b2 * in - c.a2 * y;
        return static_cast<float>(y);
    }

    void reset() { z1 = z2 = 0.0; }
};

//  ---- The processor for one track -------------------------------------------------------------

class TrackFx
{
public:
    void prepare(double rate)
    {
        sampleRate = std::max(1.0, rate);
        reset();
        configure(settings);
    }

    void reset()
    {
        for (auto& band : eqFilters)
            for (auto& f : band)
                f.reset();
        for (auto& s : splits)
            s.reset();
        for (auto& ch : allPass)
            for (auto& f : ch)
                f.reset();
        for (auto& b : bands)
        {
            b.env = 0.0;
            b.gain = 1.0f;
            b.counter = 0;
        }
    }

    //  Takes new settings. Filters keep their state, so moving a control does not click.
    void configure(const TrackFxSettings& s)
    {
        settings = s;
        settings.sanitize();

        for (int i = 0; i < kEqBands; ++i)
        {
            const auto index = static_cast<size_t>(i);
            eqBandOn[index] = settings.eqOn && std::fabs(settings.eq[index].gain) >= 0.05f;
            const auto c = makeEqBand(i, settings.eq[index], sampleRate);
            eqFilters[index][0].c = c;
            eqFilters[index][1].c = c;
        }

        const double q = 0.70710678118654752;
        for (int i = 0; i < kCrossovers; ++i)
            splits[static_cast<size_t>(i)].set(sampleRate, settings.crossover[static_cast<size_t>(i)], q);

        // Band 0 needs the all-pass of splits 1 and 2, band 1 that of split 2.
        for (int ch = 0; ch < 2; ++ch)
        {
            allPass[static_cast<size_t>(ch)][0].c = makeAllPass(sampleRate, settings.crossover[1], q);
            allPass[static_cast<size_t>(ch)][1].c = makeAllPass(sampleRate, settings.crossover[2], q);
            allPass[static_cast<size_t>(ch)][2].c = makeAllPass(sampleRate, settings.crossover[2], q);
        }

        for (int i = 0; i < kCompBands; ++i)
        {
            const auto& b = settings.comp[static_cast<size_t>(i)];
            auto& state = bands[static_cast<size_t>(i)];
            state.attackCoef = std::exp(-1.0 / (sampleRate * static_cast<double>(b.attack) * 0.001));
            state.releaseCoef = std::exp(-1.0 / (sampleRate * static_cast<double>(b.release) * 0.001));
            state.threshold = b.threshold;
            state.slope = 1.0f - 1.0f / b.ratio;
            state.makeup = std::pow(10.0f, b.makeup / 20.0f);
            state.bypass = b.bypass;
        }
    }

    bool isActive() const { return settings.eqActive() || settings.compActive(); }

    //  Processes a block in place.
    void process(float* left, float* right, int count)
    {
        for (auto& b : bands)
            b.maxReduction = 0.0f;

        if (settings.eqActive())
        {
            for (int band = 0; band < kEqBands; ++band)
            {
                const auto index = static_cast<size_t>(band);
                if (!eqBandOn[index])
                    continue;
                auto& fl = eqFilters[index][0];
                auto& fr = eqFilters[index][1];
                for (int i = 0; i < count; ++i)
                {
                    left[i] = fl.process(left[i]);
                    right[i] = fr.process(right[i]);
                }
            }
        }

        if (settings.compActive())
        {
            for (int i = 0; i < count; ++i)
                processCompressorSample(left[i], right[i]);
        }
    }

    //  The most the band turned the level down during the last block, in dB (positive).
    float gainReductionDb(int band) const { return bands[static_cast<size_t>(band)].maxReduction; }

    const TrackFxSettings& getSettings() const { return settings; }

private:
    struct Split
    {
        std::array<std::array<Biquad, 2>, 2> lp, hp;     // [channel][stage]

        void set(double rate, double freq, double q)
        {
            const auto l = makeLowPass(rate, freq, q);
            const auto h = makeHighPass(rate, freq, q);
            for (auto& ch : lp) for (auto& f : ch) f.c = l;
            for (auto& ch : hp) for (auto& f : ch) f.c = h;
        }

        void reset()
        {
            for (auto& ch : lp) for (auto& f : ch) f.reset();
            for (auto& ch : hp) for (auto& f : ch) f.reset();
        }

        void run(size_t ch, float x, float& low, float& high)
        {
            low = lp[ch][1].process(lp[ch][0].process(x));
            high = hp[ch][1].process(hp[ch][0].process(x));
        }
    };

    struct BandState
    {
        double env = 0.0;
        double attackCoef = 0.0, releaseCoef = 0.0;
        float threshold = -20.0f, slope = 0.5f, makeup = 1.0f;
        float gain = 1.0f;
        float maxReduction = 0.0f;
        int counter = 0;
        bool bypass = false;
    };

    //  Gain for a level, with a soft knee six dB wide. Returns the reduction in dB.
    static float reductionDb(float envelopeDb, float threshold, float slope)
    {
        constexpr float knee = 6.0f;
        const float over = envelopeDb - threshold;
        if (over <= -knee * 0.5f)
            return 0.0f;
        if (over >= knee * 0.5f)
            return over * slope;
        const float t = over + knee * 0.5f;
        return slope * t * t / (2.0f * knee);
    }

    void processCompressorSample(float& l, float& r)
    {
        std::array<float, kCompBands> bl {}, br {};

        const auto split = [this](size_t ch, float x, std::array<float, kCompBands>& out)
        {
            float low1, rest1, low2, rest2, low3, high3;
            splits[0].run(ch, x, low1, rest1);
            splits[1].run(ch, rest1, low2, rest2);
            splits[2].run(ch, rest2, low3, high3);

            out[0] = allPass[ch][1].process(allPass[ch][0].process(low1));
            out[1] = allPass[ch][2].process(low2);
            out[2] = low3;
            out[3] = high3;
        };

        split(0, l, bl);
        split(1, r, br);

        float outL = 0.0f, outR = 0.0f;
        for (size_t i = 0; i < kCompBands; ++i)
        {
            auto& b = bands[i];
            if (!b.bypass)
            {
                const double level = std::max(std::fabs(bl[i]), std::fabs(br[i]));
                const double coef = level > b.env ? b.attackCoef : b.releaseCoef;
                b.env = level + coef * (b.env - level);

                // The gain is worked out every fourth sample; the envelope is smooth enough
                // that this cannot be heard, and it saves most of the logarithms.
                if ((b.counter++ & 3) == 0)
                {
                    const float envDb = 20.0f * std::log10(static_cast<float>(b.env) + 1.0e-9f);
                    const float reduction = reductionDb(envDb, b.threshold, b.slope);
                    b.gain = std::pow(10.0f, -reduction / 20.0f) * b.makeup;
                    b.maxReduction = std::max(b.maxReduction, reduction);
                }

                bl[i] *= b.gain;
                br[i] *= b.gain;
            }

            outL += bl[i];
            outR += br[i];
        }

        l = outL;
        r = outR;
    }

    double sampleRate = 44100.0;
    TrackFxSettings settings;
    std::array<std::array<Biquad, 2>, kEqBands> eqFilters;      // [band][channel]
    std::array<bool, kEqBands> eqBandOn {};
    std::array<Split, kCrossovers> splits;
    std::array<std::array<Biquad, 3>, 2> allPass;               // [channel][0: f2 and 1: f3 for band 0, 2: f3 for band 1]
    std::array<BandState, kCompBands> bands;
};

}  // namespace fx

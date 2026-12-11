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
//  After those come three more effects, in this order: saturation, then (after the
//  compressor) echo and reverb. Each has its own on switch and wet/dry mix.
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
#include <vector>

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

struct SatSettings
{
    bool on = false;
    float drive = 6.0f;         // dB of gain into the shaper
    float warmth = 0.0f;        // 0..100: leans the curve to one side, which adds even harmonics
    float tone = 12000.0f;      // Hz, low-pass after the shaper
    float mix = 100.0f;         // % wet
    float output = 0.0f;        // dB
};

struct EchoSettings
{
    bool on = false;
    bool sync = true;           // time from the line length instead of milliseconds
    float timeMs = 350.0f;
    int lines = 3;              // when synced: the delay lasts this many lines
    float feedback = 40.0f;     // %
    float tone = 6000.0f;       // Hz, low-pass in the feedback path so repeats get darker
    bool pingPong = true;
    float mix = 30.0f;          // % wet
};

struct ReverbSettings
{
    bool on = false;
    float size = 50.0f;         // % (room size / decay length)
    float damping = 50.0f;      // % (how fast the highs die away)
    float preDelay = 10.0f;     // ms
    float width = 100.0f;       // % stereo spread of the tail
    float mix = 25.0f;          // % wet
};

struct TrackFxSettings
{
    bool eqOn = true;
    bool compOn = false;
    std::array<EqBand, kEqBands> eq;
    std::array<float, kCrossovers> crossover { 120.0f, 1000.0f, 6000.0f };
    std::array<CompBand, kCompBands> comp;
    SatSettings sat;
    EchoSettings echo;
    ReverbSettings reverb;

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

    void resetEffects()
    {
        sat = SatSettings();
        echo = EchoSettings();
        reverb = ReverbSettings();
    }

    bool compActive() const { return compOn; }
    bool satActive() const { return sat.on; }
    bool echoActive() const { return echo.on; }
    bool reverbActive() const { return reverb.on; }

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

        sat.drive = std::clamp(sat.drive, 0.0f, 36.0f);
        sat.warmth = std::clamp(sat.warmth, 0.0f, 100.0f);
        sat.tone = std::clamp(sat.tone, 500.0f, 20000.0f);
        sat.mix = std::clamp(sat.mix, 0.0f, 100.0f);
        sat.output = std::clamp(sat.output, -24.0f, 12.0f);

        echo.timeMs = std::clamp(echo.timeMs, 5.0f, 2000.0f);
        echo.lines = std::clamp(echo.lines, 1, 16);
        echo.feedback = std::clamp(echo.feedback, 0.0f, 95.0f);
        echo.tone = std::clamp(echo.tone, 500.0f, 20000.0f);
        echo.mix = std::clamp(echo.mix, 0.0f, 100.0f);

        reverb.size = std::clamp(reverb.size, 0.0f, 100.0f);
        reverb.damping = std::clamp(reverb.damping, 0.0f, 100.0f);
        reverb.preDelay = std::clamp(reverb.preDelay, 0.0f, 150.0f);
        reverb.width = std::clamp(reverb.width, 0.0f, 100.0f);
        reverb.mix = std::clamp(reverb.mix, 0.0f, 100.0f);
    }
};

//  ---- Saving -----------------------------------------------------------------------------
//  One line of text per track. The locale is fixed so a decimal comma can never creep in.

inline std::string toString(const TrackFxSettings& s)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "2 " << (s.eqOn ? 1 : 0) << ' ' << (s.compOn ? 1 : 0);
    for (const auto& b : s.eq)
        out << ' ' << b.freq << ' ' << b.gain << ' ' << b.q;
    for (const auto f : s.crossover)
        out << ' ' << f;
    for (const auto& b : s.comp)
        out << ' ' << b.threshold << ' ' << b.ratio << ' ' << b.attack << ' ' << b.release << ' ' << b.makeup << ' ' << (b.bypass ? 1 : 0);
    out << ' ' << (s.sat.on ? 1 : 0) << ' ' << s.sat.drive << ' ' << s.sat.warmth << ' ' << s.sat.tone << ' ' << s.sat.mix << ' ' << s.sat.output;
    out << ' ' << (s.echo.on ? 1 : 0) << ' ' << (s.echo.sync ? 1 : 0) << ' ' << s.echo.timeMs << ' ' << s.echo.lines << ' '
        << s.echo.feedback << ' ' << s.echo.tone << ' ' << (s.echo.pingPong ? 1 : 0) << ' ' << s.echo.mix;
    out << ' ' << (s.reverb.on ? 1 : 0) << ' ' << s.reverb.size << ' ' << s.reverb.damping << ' ' << s.reverb.preDelay << ' '
        << s.reverb.width << ' ' << s.reverb.mix;
    return out.str();
}

inline bool fromString(const std::string& text, TrackFxSettings& s)
{
    std::istringstream in(text);
    in.imbue(std::locale::classic());

    int version = 0, eqOn = 0, compOn = 0;
    if (!(in >> version >> eqOn >> compOn) || (version != 1 && version != 2))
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

    // Version 1 (saved before the saturation, echo and reverb existed) ends here.
    if (version >= 2)
    {
        int satOn = 0, echoOn = 0, echoSync = 0, pingPong = 0, reverbOn = 0;
        if (!(in >> satOn >> loaded.sat.drive >> loaded.sat.warmth >> loaded.sat.tone >> loaded.sat.mix >> loaded.sat.output))
            return false;
        if (!(in >> echoOn >> echoSync >> loaded.echo.timeMs >> loaded.echo.lines >> loaded.echo.feedback >> loaded.echo.tone >> pingPong >> loaded.echo.mix))
            return false;
        if (!(in >> reverbOn >> loaded.reverb.size >> loaded.reverb.damping >> loaded.reverb.preDelay >> loaded.reverb.width >> loaded.reverb.mix))
            return false;
        loaded.sat.on = satOn != 0;
        loaded.echo.on = echoOn != 0;
        loaded.echo.sync = echoSync != 0;
        loaded.echo.pingPong = pingPong != 0;
        loaded.reverb.on = reverbOn != 0;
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

//  ---- Saturation -------------------------------------------------------------------------------
//
//  A tanh waveshaper, run at twice the sample rate so the harmonics it makes do not fold
//  back as aliasing. "Warmth" shifts the curve off-centre, which adds even harmonics; the
//  DC that causes is removed afterwards. The dry signal is delayed by the oversampling
//  filters' latency so mixing wet and dry does not comb-filter.

class Saturator
{
public:
    static constexpr int kTaps = 31;                       // odd, windowed-sinc half-band
    static constexpr int kLatency = kTaps - 1;             // in input samples: the up and down filters, 15 + 15 at 2x

    Saturator() { designFilter(); }

    void prepare(double rate)
    {
        sampleRate = rate;
        reset();
    }

    void reset()
    {
        for (auto& c : channels)
        {
            c.upHistory.fill(0.0f);
            c.downHistory.fill(0.0f);
            c.dryHistory.fill(0.0f);
            c.tone.reset();
            c.dcIn = c.dcOut = 0.0;
            c.upPos = c.downPos = c.dryPos = 0;
        }
    }

    void configure(const SatSettings& s)
    {
        settings = s;
        gain = std::pow(10.0f, s.drive / 20.0f);
        bias = s.warmth * 0.01f * 0.6f;
        biasOffset = std::tanh(bias);
        outputGain = std::pow(10.0f, s.output / 20.0f);
        wet = s.mix * 0.01f;
        const auto c = makeLowPass(sampleRate, s.tone, 0.70710678118654752);
        for (auto& ch : channels)
            ch.tone.c = c;
        dcCoef = 1.0 - 6.283185307179586 * 12.0 / sampleRate;       // DC blocker at about 12 Hz
    }

    void process(float* left, float* right, int count)
    {
        run(channels[0], left, count);
        run(channels[1], right, count);
    }

private:
    //  Each history is stored twice, kTaps apart, so the last kTaps samples are always one
    //  contiguous run and no index ever needs wrapping.
    struct Channel
    {
        std::array<float, 2 * kTaps> upHistory {};
        std::array<float, 2 * kTaps> downHistory {};
        std::array<float, 2 * kTaps> dryHistory {};
        int upPos = 0, downPos = 0, dryPos = 0;
        Biquad tone;
        double dcIn = 0.0, dcOut = 0.0;
    };

    void designFilter()
    {
        const double pi = 3.14159265358979323846;
        const int centre = kTaps / 2;
        std::array<double, kTaps> raw {};
        double sum = 0.0;
        for (int k = 0; k < kTaps; ++k)
        {
            const double n = k - centre;
            const double sinc = n == 0.0 ? 0.5 : std::sin(pi * 0.5 * n) / (pi * n);                    // cutoff a quarter of the doubled rate
            const double window = 0.42 - 0.5 * std::cos(2.0 * pi * k / (kTaps - 1)) + 0.08 * std::cos(4.0 * pi * k / (kTaps - 1));
            raw[static_cast<size_t>(k)] = sinc * window;
            sum += raw[static_cast<size_t>(k)];
        }

        // Half the taps of a half-band filter are zero. Keep only the others.
        nonZero = 0;
        evenCount = oddCount = 0;
        for (int k = 0; k < kTaps; ++k)
        {
            const float tap = static_cast<float>(raw[static_cast<size_t>(k)] / sum);          // unity gain at DC
            if (std::fabs(tap) < 1.0e-7f)
                continue;
            downTap[static_cast<size_t>(nonZero)] = tap;
            downAge[static_cast<size_t>(nonZero)] = k;
            ++nonZero;
            if (k % 2 == 0)
            {
                evenTap[static_cast<size_t>(evenCount)] = tap;
                evenAge[static_cast<size_t>(evenCount)] = k / 2;
                ++evenCount;
            }
            else
            {
                oddTap[static_cast<size_t>(oddCount)] = tap;
                oddAge[static_cast<size_t>(oddCount)] = k / 2;
                ++oddCount;
            }
        }
    }

    float shape(float x) const
    {
        return std::tanh(gain * x + bias) - biasOffset;
    }

    static void push(std::array<float, 2 * kTaps>& history, int& pos, float value)
    {
        history[static_cast<size_t>(pos)] = value;
        history[static_cast<size_t>(pos + kTaps)] = value;
        pos = pos + 1 == kTaps ? 0 : pos + 1;
    }

    void run(Channel& c, float* data, int count)
    {
        for (int i = 0; i < count; ++i)
        {
            const float dry = data[i];

            // Up: two output samples per input sample (the zero stuffing is folded into
            // the two polyphase sums, and the factor of two restores the level).
            push(c.upHistory, c.upPos, dry);
            const float* up = c.upHistory.data() + (c.upPos + kTaps - 1);        // newest sample; older ones at lower addresses
            float even = 0.0f, odd = 0.0f;
            for (int j = 0; j < evenCount; ++j)
                even += evenTap[static_cast<size_t>(j)] * up[-evenAge[static_cast<size_t>(j)]];
            for (int j = 0; j < oddCount; ++j)
                odd += oddTap[static_cast<size_t>(j)] * up[-oddAge[static_cast<size_t>(j)]];

            push(c.downHistory, c.downPos, shape(2.0f * even));
            push(c.downHistory, c.downPos, shape(2.0f * odd));

            // Down: low-pass the doubled-rate signal and keep every second sample.
            const float* down = c.downHistory.data() + (c.downPos + kTaps - 1);
            float shaped = 0.0f;
            for (int j = 0; j < nonZero; ++j)
                shaped += downTap[static_cast<size_t>(j)] * down[-downAge[static_cast<size_t>(j)]];

            // Remove the DC that warmth adds, then darken with the tone control.
            const double dc = static_cast<double>(shaped) - c.dcIn + dcCoef * c.dcOut;
            c.dcIn = shaped;
            c.dcOut = dc;
            const float toned = c.tone.process(static_cast<float>(dc)) * outputGain;

            // The dry signal waits as long as the wet path took.
            push(c.dryHistory, c.dryPos, dry);
            const float delayedDry = c.dryHistory[static_cast<size_t>(c.dryPos + kTaps - 1 - kLatency / 2)];

            data[i] = delayedDry * (1.0f - wet) + toned * wet;
        }
    }

    double sampleRate = 44100.0;
    SatSettings settings;
    std::array<float, kTaps> downTap {}, evenTap {}, oddTap {};
    std::array<int, kTaps> downAge {}, evenAge {}, oddAge {};
    int nonZero = 0, evenCount = 0, oddCount = 0;
    std::array<Channel, 2> channels;
    float gain = 2.0f, bias = 0.0f, biasOffset = 0.0f, outputGain = 1.0f, wet = 1.0f;
    double dcCoef = 0.999;
};

//  ---- Echo ---------------------------------------------------------------------------------------
//
//  A stereo delay. The time is either in milliseconds or a whole number of tracker lines, so
//  it stays in step with the tempo. A ping-pong echo bounces between left and right.

class Echo
{
public:
    void prepare(double rate)
    {
        sampleRate = rate;
        const auto size = static_cast<size_t>(rate * 4.0) + 8;
        left.assign(size, 0.0f);
        right.assign(size, 0.0f);
        reset();
    }

    void reset()
    {
        std::fill(left.begin(), left.end(), 0.0f);
        std::fill(right.begin(), right.end(), 0.0f);
        writePos = 0;
        toneL = toneR = 0.0f;
        delayNow = -1.0;
    }

    void configure(const EchoSettings& s, double framesPerLine)
    {
        // Switching the echo on starts at its time; only changes made while it runs glide.
        const bool snap = !settings.on || delayNow < 0.0;
        settings = s;
        const double wanted = s.sync ? framesPerLine * s.lines : sampleRate * s.timeMs * 0.001;
        target = std::clamp(wanted, 8.0, static_cast<double>(left.size()) - 4.0);
        if (snap)
            delayNow = target;

        feedback = s.feedback * 0.01f;
        wet = s.mix * 0.01f;
        toneCoef = 1.0f - std::exp(-6.283185307179586f * s.tone / static_cast<float>(sampleRate));
    }

    void process(float* l, float* r, int count)
    {
        const auto size = static_cast<long>(left.size());
        for (int i = 0; i < count; ++i)
        {
            // The delay time glides to a new value, so changing it makes no click.
            delayNow += (target - delayNow) * 0.0004;

            const double readAt = static_cast<double>(writePos) - delayNow;
            long index = static_cast<long>(std::floor(readAt));
            const float frac = static_cast<float>(readAt - static_cast<double>(index));
            index = ((index % size) + size) % size;
            const long next = (index + 1) % size;

            const float echoL = left[static_cast<size_t>(index)] * (1.0f - frac) + left[static_cast<size_t>(next)] * frac;
            const float echoR = right[static_cast<size_t>(index)] * (1.0f - frac) + right[static_cast<size_t>(next)] * frac;

            // Feedback gets darker each pass.
            toneL += toneCoef * (echoL - toneL);
            toneR += toneCoef * (echoR - toneR);

            const float inL = l[i], inR = r[i];
            if (settings.pingPong)
            {
                left[static_cast<size_t>(writePos)] = 0.5f * (inL + inR) + feedback * toneR;
                right[static_cast<size_t>(writePos)] = feedback * toneL;
            }
            else
            {
                left[static_cast<size_t>(writePos)] = inL + feedback * toneL;
                right[static_cast<size_t>(writePos)] = inR + feedback * toneR;
            }
            writePos = (writePos + 1) % size;

            l[i] = inL * (1.0f - wet) + echoL * wet;
            r[i] = inR * (1.0f - wet) + echoR * wet;
        }
    }

private:
    double sampleRate = 44100.0;
    EchoSettings settings;
    std::vector<float> left, right;
    long writePos = 0;
    double delayNow = -1.0, target = 4410.0;
    float feedback = 0.4f, wet = 0.3f, toneCoef = 0.5f, toneL = 0.0f, toneR = 0.0f;
};

//  ---- Reverb ---------------------------------------------------------------------------------------
//
//  The classic Schroeder / Freeverb design: eight parallel comb filters with damping feed four
//  all-pass filters in series, per channel, the right channel's delays spread slightly apart.
//  A pre-delay in front of it separates the dry sound from the start of the tail.

class Reverb
{
public:
    void prepare(double rate)
    {
        sampleRate = rate;
        const double scale = rate / 44100.0;
        static const int combTunings[kCombs] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
        static const int allPassTunings[kAllPasses] = { 556, 441, 341, 225 };
        constexpr int spread = 23;

        for (int c = 0; c < 2; ++c)
        {
            for (int i = 0; i < kCombs; ++i)
                combs[static_cast<size_t>(c)][static_cast<size_t>(i)].allocate(static_cast<int>((combTunings[i] + c * spread) * scale));
            for (int i = 0; i < kAllPasses; ++i)
                allPasses[static_cast<size_t>(c)][static_cast<size_t>(i)].allocate(static_cast<int>((allPassTunings[i] + c * spread) * scale));
        }

        preDelayLine.assign(static_cast<size_t>(rate * 0.2) + 8, 0.0f);
        reset();
    }

    void reset()
    {
        for (auto& channel : combs)
            for (auto& c : channel)
                c.clear();
        for (auto& channel : allPasses)
            for (auto& a : channel)
                a.clear();
        std::fill(preDelayLine.begin(), preDelayLine.end(), 0.0f);
        preWrite = 0;
    }

    void configure(const ReverbSettings& s)
    {
        feedback = 0.70f + 0.28f * s.size * 0.01f;                    // 0.70 (small) to 0.98 (very long)
        damping = 0.05f + 0.85f * s.damping * 0.01f;
        wet = s.mix * 0.01f;
        preDelaySamples = std::clamp(static_cast<int>(sampleRate * s.preDelay * 0.001), 0, static_cast<int>(preDelayLine.size()) - 2);
        wet1 = 0.5f + 0.5f * s.width * 0.01f;
        wet2 = 0.5f - 0.5f * s.width * 0.01f;
    }

    void process(float* l, float* r, int count)
    {
        const auto size = static_cast<long>(preDelayLine.size());
        for (int i = 0; i < count; ++i)
        {
            const float inL = l[i], inR = r[i];
            const float mono = (inL + inR) * 0.015f;

            preDelayLine[static_cast<size_t>(preWrite)] = mono;
            const auto readIndex = ((preWrite - preDelaySamples) % size + size) % size;
            const float input = preDelayLine[static_cast<size_t>(readIndex)];
            preWrite = (preWrite + 1) % size;

            float outL = 0.0f, outR = 0.0f;
            for (int c = 0; c < kCombs; ++c)
            {
                outL += combs[0][static_cast<size_t>(c)].process(input, feedback, damping);
                outR += combs[1][static_cast<size_t>(c)].process(input, feedback, damping);
            }
            for (int a = 0; a < kAllPasses; ++a)
            {
                outL = allPasses[0][static_cast<size_t>(a)].process(outL);
                outR = allPasses[1][static_cast<size_t>(a)].process(outR);
            }

            const float tailL = (outL * wet1 + outR * wet2) * 3.0f;
            const float tailR = (outR * wet1 + outL * wet2) * 3.0f;
            l[i] = inL * (1.0f - wet) + tailL * wet;
            r[i] = inR * (1.0f - wet) + tailR * wet;
        }
    }

private:
    static constexpr int kCombs = 8;
    static constexpr int kAllPasses = 4;

    struct Comb
    {
        std::vector<float> buffer;
        int pos = 0;
        float store = 0.0f;

        void allocate(int length) { buffer.assign(static_cast<size_t>(std::max(1, length)), 0.0f); clear(); }
        void clear() { std::fill(buffer.begin(), buffer.end(), 0.0f); pos = 0; store = 0.0f; }

        float process(float input, float feedback, float damping)
        {
            const float out = buffer[static_cast<size_t>(pos)];
            store = out * (1.0f - damping) + store * damping;
            buffer[static_cast<size_t>(pos)] = input + store * feedback;
            if (++pos >= static_cast<int>(buffer.size()))
                pos = 0;
            return out;
        }
    };

    struct AllPass
    {
        std::vector<float> buffer;
        int pos = 0;

        void allocate(int length) { buffer.assign(static_cast<size_t>(std::max(1, length)), 0.0f); clear(); }
        void clear() { std::fill(buffer.begin(), buffer.end(), 0.0f); pos = 0; }

        float process(float input)
        {
            const float buffered = buffer[static_cast<size_t>(pos)];
            const float out = buffered - input;
            buffer[static_cast<size_t>(pos)] = input + buffered * 0.5f;
            if (++pos >= static_cast<int>(buffer.size()))
                pos = 0;
            return out;
        }
    };

    double sampleRate = 44100.0;
    std::array<std::array<Comb, kCombs>, 2> combs;
    std::array<std::array<AllPass, kAllPasses>, 2> allPasses;
    std::vector<float> preDelayLine;
    long preWrite = 0;
    int preDelaySamples = 0;
    float feedback = 0.84f, damping = 0.5f, wet = 0.25f, wet1 = 1.0f, wet2 = 0.0f;
};

//  ---- The processor for one track -------------------------------------------------------------

class TrackFx
{
public:
    void prepare(double rate)
    {
        sampleRate = std::max(1.0, rate);
        saturator.prepare(sampleRate);
        echo.prepare(sampleRate);
        reverb.prepare(sampleRate);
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
        saturator.reset();
        echo.reset();
        reverb.reset();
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

        saturator.configure(settings.sat);
        echo.configure(settings.echo, framesPerLine);
        reverb.configure(settings.reverb);
    }

    //  How long one tracker line is, so a synced echo follows the tempo.
    void setLineLength(double frames)
    {
        if (std::fabs(frames - framesPerLine) > 0.5)
        {
            framesPerLine = frames;
            echo.configure(settings.echo, framesPerLine);
        }
    }

    bool isActive() const
    {
        return settings.eqActive() || settings.compActive() || settings.satActive()
               || settings.echoActive() || settings.reverbActive();
    }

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

        if (settings.satActive())
            saturator.process(left, right, count);

        if (settings.compActive())
        {
            for (int i = 0; i < count; ++i)
                processCompressorSample(left[i], right[i]);
        }

        if (settings.echoActive())
            echo.process(left, right, count);

        if (settings.reverbActive())
            reverb.process(left, right, count);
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
    Saturator saturator;
    Echo echo;
    Reverb reverb;
    double framesPerLine = 5512.5;
};

}  // namespace fx

//  Standalone tests for Source/TrackFx.h. No JUCE needed.
//
//    g++ -std=c++17 -O2 -I Source Tests/fx_test.cpp -o fx_test && ./fx_test

#include "TrackFx.h"

#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

static int failures = 0;
#define CHECK(cond, ...)                                                 \
    do {                                                                 \
        if (!(cond)) {                                                   \
            ++failures;                                                  \
            std::printf("FAIL  line %d  %s  ", __LINE__, #cond);        \
            std::printf(__VA_ARGS__);                                    \
            std::printf("\n");                                           \
        }                                                                \
    } while (0)

constexpr double kSR = 44100.0;
constexpr double kPi = 3.14159265358979323846;

//  Runs a sine through a TrackFx and returns the output level in dB relative to the input
//  level, measured after the filters have settled.
static double gainAt(fx::TrackFx& unit, double freq, double amplitude = 0.25)
{
    unit.reset();
    const int total = static_cast<int>(kSR * 0.6);
    std::vector<float> l(static_cast<size_t>(total)), r;
    for (int i = 0; i < total; ++i)
        l[static_cast<size_t>(i)] = static_cast<float>(amplitude * std::sin(2.0 * kPi * freq * i / kSR));
    r = l;

    unit.process(l.data(), r.data(), total);

    double sum = 0.0;
    int count = 0;
    for (int i = total / 2; i < total; ++i)
    {
        sum += static_cast<double>(l[static_cast<size_t>(i)]) * l[static_cast<size_t>(i)];
        ++count;
    }
    const double rms = std::sqrt(sum / count);
    return 20.0 * std::log10(rms / (amplitude / std::sqrt(2.0)));
}

static void testEqBell()
{
    fx::TrackFxSettings s;
    s.eq[3].freq = 1000.0f;
    s.eq[3].gain = 12.0f;
    s.eq[3].q = 1.0f;

    fx::TrackFx unit;
    unit.prepare(kSR);
    unit.configure(s);

    const double at1k = gainAt(unit, 1000.0);
    const double at100 = gainAt(unit, 100.0);
    const double at10k = gainAt(unit, 10000.0);
    std::printf("EQ bell +12 dB at 1 kHz: 1k %.2f dB, 100 Hz %.2f dB, 10k %.2f dB\n", at1k, at100, at10k);
    CHECK(std::fabs(at1k - 12.0) < 0.3, "bell centre %.2f", at1k);
    CHECK(std::fabs(at100) < 0.6 && std::fabs(at10k) < 0.6, "bell leaked: %.2f %.2f", at100, at10k);

    //  The curve the editor draws must match what the filter really does.
    const double drawn = fx::eqResponseDb(s, kSR, 1000.0);
    const double drawnOff = fx::eqResponseDb(s, kSR, 2000.0);
    unit.configure(s);
    const double measuredOff = gainAt(unit, 2000.0);
    std::printf("drawn curve: %.2f dB at 1k (measured %.2f), %.2f dB at 2k (measured %.2f)\n", drawn, at1k, drawnOff, measuredOff);
    CHECK(std::fabs(drawn - at1k) < 0.2 && std::fabs(drawnOff - measuredOff) < 0.2, "drawn curve differs from the filter");
}

static void testEqShelves()
{
    fx::TrackFxSettings s;
    s.eq[0].freq = 100.0f;
    s.eq[0].gain = 6.0f;
    s.eq[7].freq = 8000.0f;
    s.eq[7].gain = -9.0f;

    fx::TrackFx unit;
    unit.prepare(kSR);
    unit.configure(s);

    const double low = gainAt(unit, 25.0);
    const double mid = gainAt(unit, 1000.0);
    const double high = gainAt(unit, 16000.0);
    std::printf("shelves: 25 Hz %.2f dB (+6), 1 kHz %.2f dB (0), 16 kHz %.2f dB (-9)\n", low, mid, high);
    CHECK(std::fabs(low - 6.0) < 0.6, "low shelf %.2f", low);
    CHECK(std::fabs(mid) < 0.4, "shelves changed the middle %.2f", mid);
    CHECK(std::fabs(high + 9.0) < 0.8, "high shelf %.2f", high);
}

static void testFlatEqIsOff()
{
    fx::TrackFxSettings s;
    CHECK(!s.eqActive() && !s.compActive(), "a default track should have no processing");
    fx::TrackFx unit;
    unit.prepare(kSR);
    unit.configure(s);
    CHECK(!unit.isActive(), "default unit reports itself active");
}

//  With the thresholds at 0 dB and ratio 1 the compressor does nothing, so the four bands
//  must add back up to the input at every frequency.
static void testCrossoverSumsFlat()
{
    fx::TrackFxSettings s;
    s.compOn = true;
    for (auto& b : s.comp)
    {
        b.threshold = 0.0f;
        b.ratio = 1.0f;
    }

    fx::TrackFx unit;
    unit.prepare(kSR);
    unit.configure(s);

    double worst = 0.0;
    double worstFreq = 0.0;
    for (const double f : { 30.0, 60.0, 100.0, 120.0, 140.0, 300.0, 700.0, 1000.0, 1200.0, 3000.0, 5800.0, 6000.0, 6400.0, 10000.0, 16000.0 })
    {
        const double g = gainAt(unit, f);
        if (std::fabs(g) > worst) { worst = std::fabs(g); worstFreq = f; }
    }
    std::printf("crossover sum: worst deviation from flat %.3f dB (at %.0f Hz)\n", worst, worstFreq);
    CHECK(worst < 0.3, "the bands do not sum flat: %.3f dB at %.0f Hz", worst, worstFreq);
}

static void testCompressionAmount()
{
    //  A 1 kHz sine at -12 dBFS peak sits in band 2 (120 Hz to 1 kHz is band 1... 1 kHz is the
    //  top of band 1, so use 2 kHz, band 2). Threshold -30, ratio 4: 18 dB over, so about
    //  13.5 dB of reduction.
    fx::TrackFxSettings s;
    s.compOn = true;
    for (auto& b : s.comp)
        b.threshold = 0.0f, b.ratio = 1.0f;
    s.comp[2].threshold = -30.0f;
    s.comp[2].ratio = 4.0f;
    s.comp[2].attack = 1.0f;
    s.comp[2].release = 50.0f;

    fx::TrackFx unit;
    unit.prepare(kSR);
    unit.configure(s);

    const double amplitude = std::pow(10.0, -12.0 / 20.0);
    const double g = gainAt(unit, 2500.0, amplitude);
    const double reduction = unit.gainReductionDb(2);
    std::printf("compressor: 2.5 kHz at -12 dB, threshold -30 ratio 4: level change %.2f dB, meter %.2f dB (expect about -13.5)\n", g, reduction);
    CHECK(g < -11.5 && g > -15.5, "compression amount %.2f", g);
    CHECK(reduction > 11.0 && reduction < 16.0, "meter %.2f", reduction);
}

static void testBandsAreIndependent()
{
    //  Loud low tone and quiet high tone. Only the low band may be turned down.
    fx::TrackFxSettings s;
    s.compOn = true;
    for (auto& b : s.comp)
        b.threshold = 0.0f, b.ratio = 1.0f;
    s.comp[0].threshold = -30.0f;
    s.comp[0].ratio = 10.0f;
    s.comp[0].attack = 1.0f;

    fx::TrackFx unit;
    unit.prepare(kSR);
    unit.configure(s);

    const int total = static_cast<int>(kSR * 0.8);
    std::vector<float> l(static_cast<size_t>(total)), r;
    for (int i = 0; i < total; ++i)
        l[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(2.0 * kPi * 60.0 * i / kSR) + 0.05 * std::sin(2.0 * kPi * 8000.0 * i / kSR));
    r = l;
    unit.process(l.data(), r.data(), total);

    //  Measure the 8 kHz part with a one-pole high-pass-ish trick: difference of neighbours.
    double high = 0.0, low = 0.0;
    int n = 0;
    for (int i = total / 2; i < total - 1; ++i, ++n)
    {
        const double d = l[static_cast<size_t>(i + 1)] - l[static_cast<size_t>(i)];
        high += d * d;
        low += static_cast<double>(l[static_cast<size_t>(i)]) * l[static_cast<size_t>(i)];
    }
    low = std::sqrt(low / n);
    std::printf("independent bands: low band meter %.1f dB, high band meter %.1f dB, 60 Hz level %.3f (was 0.354)\n",
                unit.gainReductionDb(0), unit.gainReductionDb(3), low);
    CHECK(unit.gainReductionDb(0) > 10.0, "low band not compressed");
    CHECK(unit.gainReductionDb(3) < 0.5, "high band was touched: %.2f", unit.gainReductionDb(3));
    CHECK(low < 0.2, "low tone not turned down");
}

static void testTracksDoNotShare()
{
    //  Two units with different settings must not affect each other.
    fx::TrackFxSettings a, b;
    a.eq[3].gain = 12.0f;
    b.eq[3].gain = -12.0f;

    fx::TrackFx ua, ub;
    ua.prepare(kSR);
    ub.prepare(kSR);
    ua.configure(a);
    ub.configure(b);
    const double ga = gainAt(ua, 800.0), gb = gainAt(ub, 800.0);
    std::printf("two tracks: %.1f dB and %.1f dB\n", ga, gb);
    CHECK(ga > 10.0 && gb < -10.0, "settings leaked between units");
}

static void testSerialisation()
{
    fx::TrackFxSettings s;
    s.eqOn = false;
    s.compOn = true;
    s.eq[2].freq = 432.5f;
    s.eq[2].gain = -7.25f;
    s.eq[2].q = 2.5f;
    s.crossover = { 200.0f, 1500.0f, 7000.0f };
    s.comp[1].threshold = -33.5f;
    s.comp[1].ratio = 6.0f;
    s.comp[2].bypass = true;

    const auto text = fx::toString(s);
    fx::TrackFxSettings back;
    CHECK(fx::fromString(text, back), "could not read back: %s", text.c_str());
    CHECK(back.eqOn == s.eqOn && back.compOn == s.compOn, "flags");
    CHECK(std::fabs(back.eq[2].freq - 432.5f) < 1e-3f && std::fabs(back.eq[2].gain + 7.25f) < 1e-3f, "eq values");
    CHECK(std::fabs(back.crossover[1] - 1500.0f) < 1e-3f && back.comp[2].bypass, "comp values");
    CHECK(std::fabs(back.comp[1].threshold + 33.5f) < 1e-3f, "threshold");

    fx::TrackFxSettings untouched;
    CHECK(!fx::fromString("nonsense", untouched) && !fx::fromString("1 1 1 5", untouched), "bad text accepted");
    std::printf("saved form: %zu characters\n", text.size());
}

static void testSanitise()
{
    fx::TrackFxSettings s;
    s.eq[1].gain = 80.0f;
    s.eq[1].freq = 5.0f;
    s.crossover = { 5000.0f, 100.0f, 200.0f };
    s.comp[0].ratio = 0.1f;
    s.sanitize();
    CHECK(s.eq[1].gain <= 18.0f && s.eq[1].freq >= 20.0f, "eq not clamped");
    CHECK(s.crossover[0] < s.crossover[1] && s.crossover[1] < s.crossover[2], "crossovers not kept in order");
    CHECK(s.comp[0].ratio >= 1.0f, "ratio not clamped");
}

static void testStaysFiniteOnLoudNoise()
{
    fx::TrackFxSettings s;
    s.compOn = true;
    for (auto& band : s.eq) band.gain = 15.0f;
    for (auto& b : s.comp) { b.threshold = -40.0f; b.ratio = 20.0f; b.attack = 0.5f; b.makeup = 12.0f; }

    fx::TrackFx unit;
    unit.prepare(kSR);
    unit.configure(s);
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    std::vector<float> l(44100), r(44100);
    for (auto& v : l) v = d(rng);
    r = l;
    unit.process(l.data(), r.data(), 44100);
    bool finite = true;
    for (float v : l) finite = finite && std::isfinite(v);
    CHECK(finite, "output went non-finite");
}

static void testCpu()
{
    fx::TrackFxSettings s;
    s.compOn = true;
    for (auto& band : s.eq) band.gain = 4.0f;
    for (auto& b : s.comp) b.threshold = -30.0f, b.ratio = 3.0f;

    fx::TrackFx units[8];
    for (auto& u : units) { u.prepare(kSR); u.configure(s); }

    std::mt19937 rng(9);
    std::uniform_real_distribution<float> d(-0.5f, 0.5f);
    const int block = 512;
    std::vector<float> l(block), r(block);
    const int blocks = static_cast<int>(3.0 * kSR / block);
    const auto t0 = std::chrono::steady_clock::now();
    double sink = 0.0;
    for (int b = 0; b < blocks; ++b)
        for (auto& u : units)
        {
            for (auto& v : l) v = d(rng);
            r = l;
            u.process(l.data(), r.data(), block);
            sink += l[7];
        }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("8 tracks, EQ (8 bands) + 4-band compressor, 3 s of audio: %.3f s of CPU (%.1f%% of real time) [%g]\n", secs, secs / 3.0 * 100.0, sink);
    CHECK(secs < 3.0, "too slow");
}

int main()
{
    testFlatEqIsOff();
    testEqBell();
    testEqShelves();
    testCrossoverSumsFlat();
    testCompressionAmount();
    testBandsAreIndependent();
    testTracksDoNotShare();
    testSerialisation();
    testSanitise();
    testStaysFiniteOnLoudNoise();
    testCpu();

    if (failures == 0)
        std::printf("\nALL FX TESTS PASSED\n");
    else
        std::printf("\n%d CHECK(S) FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}

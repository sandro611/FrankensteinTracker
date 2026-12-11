#pragma once

#include <array>
#include <functional>
#include <memory>

#include "Processor.h"
#include "Shared.h"

//  The editor for one track's EQ and multiband compressor (see TrackFx.h). It opens over the
//  lower part of the window. Every track keeps its own settings; this panel shows and edits
//  the settings of the track it is pointed at.
class FxPanel final : public juce::Component, private juce::Timer
{
public:
    explicit FxPanel(FrankensteinAudioProcessor& processorToUse);
    ~FxPanel() override;

    struct ParamSpec
    {
        const char* name;
        double minimum, maximum, step, defaultValue, skewMidPoint;
        const char* suffix;
    };

    //  Points the panel at a track and loads that track's settings into the controls.
    void setTrack(int newTrack);

    //  Reads the current track's settings again (after a project was loaded, say).
    void reload() { setTrack(track); }
    int getTrack() const { return track; }

    std::function<void()> onClose;
    std::function<void(int)> onTrackChanged;

    void paint(juce::Graphics& graphics) override;
    void resized() override;
    void visibilityChanged() override;

private:
    class EqGraph;

    void timerCallback() override;

    void commit(bool refresh = true);       // sanitise, hand to the processor, refresh the controls
    double sampleRate() const;
    void refreshControls();
    void refreshLabels();
    juce::String bandName(int band) const;

    FrankensteinAudioProcessor& processor;
    int track = 0;
    fx::TrackFxSettings current;
    bool updating = false;

    std::unique_ptr<EqGraph> graph;

    juce::ComboBox trackBox;
    juce::TextButton eqOnButton { "EQ ON" };
    juce::TextButton compOnButton { "COMPRESSOR ON" };
    juce::TextButton resetEqButton { "RESET EQ" };
    juce::TextButton resetCompButton { "RESET COMPRESSOR" };
    juce::TextButton closeButton { "CLOSE" };

    juce::Label bandLabel, freqLabel, gainLabel, qLabel;
    juce::Slider freqSlider, gainSlider, qSlider;

    std::array<juce::Label, fx::kCrossovers> crossoverLabels;
    std::array<juce::Slider, fx::kCrossovers> crossoverSliders;

    static constexpr int paramsPerBand = 5;     // threshold, ratio, attack, release, makeup
    std::array<std::array<juce::Label, paramsPerBand>, fx::kCompBands> compLabels;
    std::array<std::array<juce::Slider, paramsPerBand>, fx::kCompBands> compSliders;
    std::array<juce::TextButton, fx::kCompBands> bypassButtons;

    std::array<juce::Rectangle<int>, fx::kCompBands> bandHeaders;
    juce::Rectangle<int> eqTitleArea, compTitleArea;
    std::array<float, fx::kCompBands> shownReduction {};
};

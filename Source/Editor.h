#pragma once

#include "Processor.h"
#include <functional>

class TrackerGrid final : public juce::Component, private juce::Timer
{
public:
    explicit TrackerGrid(FrankensteinAudioProcessor& processorToUse);

    void setNoteInput(int note, int velocity, int slice);
    void setEffectInput(int slot, int effect, int amount);
    void setEffectParams(int slot, const std::array<int, FrankensteinAudioProcessor::effectParamCount - 1>& params);
    void applyEffectToSelectedLine();

    bool applyEffectSlotToSelectedLine(int slot);

    void setSelectedTrack(int track);
    void setSelectedLine(int line);
    int getSelectedTrack() const { return selectedTrack; }
    int getSelectedLine() const { return selectedLine; }

    void paint(juce::Graphics& graphics) override;
    void resized() override {}
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override;

    std::function<void(int)> onTrackSelected;
    std::function<void(int, int)> onCellSelected;

private:
    void parentHierarchyChanged() override;
    void selectTrack(int track);
    void timerCallback() override;
    void updateRepaintTimer();
    juce::String noteName(int note) const;

    static constexpr int lineNumberWidth = 54;
    static constexpr int headerHeight = 31;
    static constexpr int rowHeight = 24;

    bool hitTestCell(juce::Point<int> position, int& line, int& track) const;

    FrankensteinAudioProcessor& processor;
    int inputNote = 60;
    int inputVelocity = 100;
    int inputSlice = 0;
    int inputEffectSlot = 0;
    int inputEffect = FrankensteinAudioProcessor::noEffect;
    int inputEffectAmount = 64;
    std::array<int, FrankensteinAudioProcessor::effectParamCount - 1> inputEffectParams { 64, 64, 64 };
    int selectedTrack = 0;
    int selectedLine = 0;

    int lastPaintedLine = -2;
};

// Waveform display with editable sample editing: draggable trim handles at the
// outer edges and draggable slice markers in between.
class SampleWaveformView final : public juce::Component, private juce::Timer
{
public:
    explicit SampleWaveformView(FrankensteinAudioProcessor& processorToUse);

    void setTrack(int track);
    void paint(juce::Graphics& graphics) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;

    std::function<void()> onEdit;

private:
    void parentHierarchyChanged() override;
    void timerCallback() override;
    void refreshSampleBounds();
    bool hitTestMarker(juce::Point<int> position, int& markerIndex) const;
    void applyMarkerDrag(int markerIndex, float fraction);

    FrankensteinAudioProcessor& processor;
    int track = 0;

    juce::Rectangle<float> inner {};
    int sampleFrames = 0;
    float regionStartFraction = 0.0f;
    float regionEndFraction = 1.0f;

    int draggingMarker = -1;
    int hoverMarker = -1;
};

class FrankensteinAudioProcessorEditor final : public juce::AudioProcessorEditor
{
public:
    explicit FrankensteinAudioProcessorEditor(FrankensteinAudioProcessor& processor);
    ~FrankensteinAudioProcessorEditor() override = default;

    void paint(juce::Graphics& graphics) override;
    void resized() override;

    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

private:
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;

    static void styleSlider(juce::Slider& slider, const juce::String& suffix = {});
    static void styleCombo(juce::ComboBox& combo);
    void refreshSampleControls();
    void refreshClipButtons();
    void refreshCellSelection(int line, int track);
    void refreshSampleEditLabels();
    void commitSampleSettings();
    void chooseSampleFile();

    void refreshEffectSlotPanel();
    void commitEffectSlot(int slot);
    void updateEffectParamLabels(int slot);

    FrankensteinAudioProcessor& processor;
    TrackerGrid grid;
    juce::Viewport trackerViewport;
    SampleWaveformView waveform;
    std::unique_ptr<juce::FileChooser> fileChooser;

    juce::TextButton runButton { "RUN" };
    juce::ToggleButton hostSyncButton { "HOST SYNC" };
    juce::ComboBox patternBox;
    std::array<juce::TextButton, FrankensteinAudioProcessor::patternCount> clipButtons;
    juce::ComboBox lengthBox;
    juce::ComboBox selectedTrackBox;
    juce::ComboBox sliceBox;
    juce::ComboBox noteInputBox;

    juce::ComboBox effectSlotBox;
    juce::ComboBox lineEffectBox;
    juce::Slider lineEffectAmountSlider;
    std::array<juce::Slider, FrankensteinAudioProcessor::effectParamCount - 1> effectParamSliders {};
    std::array<juce::Label, FrankensteinAudioProcessor::effectParamCount - 1> effectParamLabels {};

    juce::ComboBox lineEffectBox2;
    juce::Slider lineEffectAmountSlider2;
    std::array<juce::Slider, FrankensteinAudioProcessor::effectParamCount - 1> effectParamSliders2 {};
    std::array<juce::Label, FrankensteinAudioProcessor::effectParamCount - 1> effectParamLabels2 {};

    juce::Slider trimStartSlider;
    juce::Slider trimEndSlider;
    juce::Slider fadeInSlider;
    juce::Slider fadeOutSlider;
    juce::Slider gainSlider;
    juce::TextButton normalizeButton { "NORMALIZE" };
    juce::TextButton reverseSampleButton { "REVERSE" };
    juce::TextButton clearTrimButton { "CLEAR TRIM" };
    juce::ToggleButton loopButton { "LOOP SLICE" };
    juce::Slider tuneSemiSlider;
    juce::Slider tuneCentsSlider;

    juce::Slider velocitySlider;
    juce::Slider tempoSlider;
    juce::Slider masterSlider;
    juce::TextButton loadSampleButton { "LOAD SAMPLE" };
    juce::TextButton chopButton { "EVEN SLICES" };
    juce::TextButton clearButton { "CLEAR PATTERN" };
    juce::TextButton writeEffectButton { "WRITE FX TO LINE" };

    juce::Label brandLabel;
    juce::Label subtitleLabel;
    juce::Label patternLabel;
    juce::Label clipLabel;
    juce::Label effectLabel;
    juce::Label effectAmountLabel;
    juce::Label effectLabel2;
    juce::Label effectAmountLabel2;
    juce::Label selectedCellLabel;
    juce::Label lengthLabel;
    juce::Label trackLabel;
    juce::Label sliceLabel;
    juce::Label noteLabel;
    juce::Label velocityLabel;
    juce::Label tempoLabel;
    juce::Label masterLabel;
    juce::Label sampleNameLabel;
    juce::Label footerLabel;
    juce::Label hotkeyLabel;

    juce::Label editSectionLabel;
    juce::Label trimStartLabel;
    juce::Label trimEndLabel;
    juce::Label fadeInLabel;
    juce::Label fadeOutLabel;
    juce::Label gainLabel;
    juce::Label tuneLabel;

    std::array<juce::Label, FrankensteinAudioProcessor::channelCount> trackLabels;
    std::array<juce::Slider, FrankensteinAudioProcessor::channelCount> trackGains;
    std::array<juce::ToggleButton, FrankensteinAudioProcessor::channelCount> trackMutes;
    std::unique_ptr<ComboAttachment> patternAttachment;
    std::unique_ptr<ComboAttachment> lengthAttachment;
    std::unique_ptr<ButtonAttachment> runAttachment;
    std::unique_ptr<ButtonAttachment> syncAttachment;
    std::unique_ptr<SliderAttachment> tempoAttachment;
    std::unique_ptr<SliderAttachment> masterAttachment;
    std::array<std::unique_ptr<SliderAttachment>, FrankensteinAudioProcessor::channelCount> trackGainAttachments;
    std::array<std::unique_ptr<ButtonAttachment>, FrankensteinAudioProcessor::channelCount> trackMuteAttachments;

    bool updatingFromModel = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FrankensteinAudioProcessorEditor)
};

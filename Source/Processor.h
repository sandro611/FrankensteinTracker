#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <memory>
#include <vector>

// FrankensteinTracker - eight sample tracks, sixteen patterns, vertical
// tracker layout. Two effect slots per line, each with an amount and three
// shape controls that change meaning with the chosen effect.
class FrankensteinAudioProcessor final : public juce::AudioProcessor
{
public:
    static constexpr int channelCount = 8;
    static constexpr int lineCount = 128;
    static constexpr int patternCount = 16;
    static constexpr int voicesPerTrack = 4;
    static constexpr int effectSlots = 2;
    static constexpr int maxSlices = 32;

    // An effect slot exposes an amount plus three shape parameters.
    static constexpr int effectParamCount = 4;

    static constexpr int noEffect = 0;
    static constexpr int reverseEffect = 1;
    static constexpr int echoEffect = 2;
    static constexpr int reverbEffect = 3;
    static constexpr int distortionEffect = 4;
    static constexpr int granularEffect = 5;
    static constexpr int effectCount = 6;

    struct EffectSlot
    {
        int effect = noEffect;
        int amount = 64;
        std::array<int, effectParamCount - 1> params { 64, 64, 64 };
    };

    struct Cell
    {
        int note = -1;
        int velocity = 100;
        int slice = 0;
        std::array<EffectSlot, effectSlots> effects {};
    };

    struct SampleSettings
    {
        int startFrame = 0;
        int endFrame = 0;
        float gain = 1.0f;
        float fadeInFrames = 0.0f;
        float fadeOutFrames = 0.0f;
        bool reverse = false;
        bool normalize = false;
        bool loopSlices = true;
        int tuneSemitones = 0;
        int tuneCents = 0;

        // Slice boundaries as fractions of the trimmed region.
        std::array<float, maxSlices + 1> slicePoints {};
        int slicePointCount = 0;
    };

    struct SampleView
    {
        const juce::AudioBuffer<float>* buffer = nullptr;
        juce::String name;
        double sampleRate = 0.0;
        int sliceCount = 0;
        SampleSettings settings;

        // Playback readout for the waveform highlight: which slice this track
        // is sounding right now, and how far through the slice the read head
        // has travelled. -1 means nothing is playing on this track.
        int playingSlice = -1;
        float playingPosition = 0.0f;
    };

    FrankensteinAudioProcessor();
    ~FrankensteinAudioProcessor() override;

    void prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 5.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destinationData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState parameters;

    Cell getCell(int pattern, int channel, int line) const;
    void setCell(int pattern, int channel, int line, Cell cell);
    void clearCurrentPattern();
    int getCurrentPattern() const;
    int getPatternLength() const;
    int getPlayingLine() const { return playingLine.load(std::memory_order_relaxed); }

    bool loadSample(int channel, const juce::File& file, juce::String& errorMessage);
    SampleView getSampleView(int channel) const;

    // The slice a track is currently sounding, or -1 when silent. Read by the
    // waveform view from its repaint timer.
    int getPlayingSlice(int channel) const;
    juce::String getSamplePath(int channel) const;

    void setSliceCount(int channel, int count);
    int getSliceCount(int channel) const;

    bool setSlicePoint(int channel, int index, float fraction);
    float getSlicePoint(int channel, int index) const;

    SampleSettings getSampleSettings(int channel) const;
    void setSampleSettings(int channel, SampleSettings settings);

    void normaliseSample(int channel);
    void reverseSample(int channel);
    void clearTrim(int channel);

    static juce::String effectParameterName(int effect, int paramIndex);

private:
    struct Sample;

    static constexpr int delayBufferSize = 16384;

    struct Voice
    {
        bool active = false;
        Sample* sample = nullptr;
        double position = 0.0;
        int startSample = 0;
        int endSample = 0;
        double playbackRate = 1.0;
        float velocity = 1.0f;

        int settingsStart = 0;
        int settingsEnd = 0;
        float settingsGain = 1.0f;
        float settingsFadeIn = 0.0f;
        float settingsFadeOut = 0.0f;
        bool settingsLoop = true;

        std::array<int, effectSlots> slotEffect { { noEffect, noEffect } };
        std::array<int, effectSlots> slotAmount { { 64, 64 } };
        std::array<std::array<int, effectParamCount - 1>, effectSlots> slotParams {};

        int delayWrite = 0;
        int delayLength = 2048;
        int grainAge = 0;
        int tailSamples = 0;
        bool sourceFinished = false;

        double stretchRate = 1.0;
        double reverseRamp = 0.0;

        // Heap-allocated, not embedded: an inline std::array this size would
        // put several megabytes of zeroed memory inside the constructor, which
        // the host runs on its message thread when the plugin is inserted.
        // These are sized in prepareToPlay instead.
        std::vector<float> delayLeft;
        std::vector<float> delayRight;
    };

    using Track = std::array<Cell, lineCount>;
    using Pattern = std::array<Track, channelCount>;
    using PatternBank = std::array<Pattern, patternCount>;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void initialiseEmptyPatterns();
    void beginLine(int absoluteLine, int sampleOffset, juce::MidiBuffer& outputMidi);
    void stopVoices(juce::MidiBuffer& outputMidi);
    void setVoiceEffect(Voice& voice, int slot, int effect, int amount, const std::array<int, effectParamCount - 1>& params);
    void renderVoice(Voice& voice, float trackGain, double hostSampleRate, float& left, float& right);

    static int lineForPpq(double ppq);
    static double ppqForLine(int line);

    static void buildEqualSlicePoints(SampleSettings& settings, int sliceCount);
    static int sliceCountFromPoints(const SampleSettings& settings);

    static double scaleParam(int value, double minimum, double maximum, bool logarithmic = false);

    mutable juce::SpinLock patternLock;
    PatternBank patternBank {};
    std::array<std::array<Voice, voicesPerTrack>, channelCount> voices {};
    std::array<int, channelCount> voiceCursors {};
    std::array<int, channelCount> activeMidiNotes {};
    std::atomic<int> playingLine { -1 };

    // Which slice each track is sounding, and how far through it. Written by
    // the audio thread, read by the editor.
    std::array<std::atomic<int>, channelCount> playingSlices {};
    std::array<std::atomic<float>, channelCount> playingPositions {};

    bool formatsRegistered = false;
    double preparedSampleRate = 44100.0;
    double internalPpq = 0.0;
    int lastAbsoluteLine = -1;
    int lastPattern = -1;
    int lastPatternLength = 0;

    std::array<Cell, channelCount> lineSnapshot {};

    juce::AudioFormatManager formatManager;
    mutable juce::SpinLock sampleLock;
    std::vector<std::unique_ptr<Sample>> sampleStorage;
    std::array<std::atomic<Sample*>, channelCount> currentSamples {};
    std::array<std::atomic<int>, channelCount> sliceCounts {};
    std::array<juce::String, channelCount> samplePaths {};
    std::array<SampleSettings, channelCount> sampleSettings {};

    mutable juce::SpinLock settingsLock;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FrankensteinAudioProcessor)
};

#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <mutex>
#include <memory>
#include <vector>

//  FrankensteinTracker2
//
//  Eight sample tracks, sixteen patterns, vertical tracker layout. One command
//  column per line. Effects are PER NOTE and TIMED WITHIN THE LINE, which is
//  what lets delay and cut exist at all: a note can start late and stop early
//  inside its own row.
class FrankensteinAudioProcessor final : public juce::AudioProcessor
{
public:
    static constexpr int channelCount   = 8;
    static constexpr int lineCount      = 128;
    static constexpr int patternCount   = 16;
    static constexpr int voicesPerTrack = 4;
    static constexpr int maxSlices      = 32;

    //  Ticks per line. Effects that happen part-way through a row are measured
    //  in these, so 6 gives a usable spread without being fussy.
    static constexpr int ticksPerLine = 6;

    //  The six per-note effects.
    enum Command
    {
        CmdNone = 0,
        CmdPitchSlide,   // Bxy  slide to the next note on this track, x speed
        CmdVibrato,      // 4xy  pitch modulation, x speed y depth
        CmdArpeggio,     // 0xy  cycle x then y semitones while the note sounds
        CmdRoll,         // Exy  repeat the note x times per row, for y rows
        CmdDelay,        // Dxx  start the note x ticks into the line
        CmdCut,          // Cxx  stop the note x ticks into the line
        numCommands
    };

    struct CommandCell
    {
        int command = CmdNone;
        int valueX = 0;
        int valueY = 0;
    };

    struct Cell
    {
        int note = -1;
        int velocity = 100;
        int slice = 0;
        CommandCell command {};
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

        std::array<float, maxSlices + 1> slicePoints {};
        int slicePointCount = 2;
    };

    struct SampleView
    {
        const juce::AudioBuffer<float>* buffer = nullptr;
        juce::String name;
        double sampleRate = 0.0;
        int sliceCount = 0;
        SampleSettings settings;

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
    const juce::String getName() const override { return "FrankensteinTracker2"; }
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
    bool loadSample(int channel, const juce::File& file, juce::String& errorMessage, bool resetSettings);
    SampleView getSampleView(int channel) const;

    int getPlayingSlice(int channel) const;
    juce::String getSamplePath(int channel) const;

    //  Set from the restored state when a track's saved sample file could not
    //  be opened, and the path it was expected at.
    bool isSampleMissing(int channel) const;
    juce::String getExpectedSampleName(int channel) const;

    //  State changed. The editor re-reads everything through one path when this
    //  fires, rather than each control polling or guessing with a timer.
    std::function<void()> onStateRestored;

    //  ---- sample library ----
    static juce::File librarySettingsFile();
    juce::File getLibraryFolder() const;
    void setLibraryFolder(const juce::File& folder, bool saveToDisk);
    void restoreLibraryFolder();
    juce::StringArray getLibraryEntries() const;
    juce::File libraryEntryFile(const juce::String& name) const;
    bool loadLibraryEntry(int channel, const juce::String& name, juce::String& errorMessage);

    juce::String exportCurrentSample(int channel, juce::String& errorMessage);
    juce::String libraryEntryBaseName(int channel) const;

    //  ---- pattern files ----
    //  A pattern saved to disk, independent of the host's project state. The
    //  host does not reliably ask this plugin to save twice, so the pattern can
    //  be written and read back through these instead.
    static juce::File patternFolderSettingsFile();
    juce::File getPatternFolder() const;
    void setPatternFolder(const juce::File& folder, bool saveToDisk);
    void restorePatternFolder();

    //  Writes every non-empty cell, plus the pattern length and track settings,
    //  to <folder>/<name>.fpat. Returns the full path, or empty on failure.
    juce::String savePatternToFile(const juce::String& name, juce::String& errorMessage);

    //  Reads a .fpat back. Replaces the current pattern bank.
    bool loadPatternFromFile(const juce::File& file, juce::String& errorMessage);

    juce::StringArray getPatternFileNames() const;

    void setSliceCount(int channel, int count);
    int getSliceCount(int channel) const;

    bool setSlicePoint(int channel, int index, float fraction);
    float getSlicePoint(int channel, int index) const;

    SampleSettings getSampleSettings(int channel) const;
    void setSampleSettings(int channel, SampleSettings settings);

    void normaliseSample(int channel);
    void reverseSample(int channel);
    void clearTrim(int channel);

    static juce::String commandName(int command);
    static char commandLetter(int command);

private:
    struct Sample;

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

        bool sourceFinished = false;

        //  ---- timing within the line ----
        //  Every effect is measured against this, which is what makes delay and
        //  cut possible: the voice knows how far into its own row it is.
        int tick = 0;
        int startTick = 0;      // delay: do not sound before this
        int cutTick = -1;       // cut: stop at this, -1 for "no cut"
        int framesPerTick = 1;  // how long one tick of this line lasts

        //  ---- per-note effect state ----
        double basePlaybackRate = 1.0;
        double glideTarget = 0.0;
        double glideSpeed = 0.0;

        int vibratoSpeed = 0, vibratoDepth = 0;
        double modulationPhase = 0.0;

        int arpX = 0, arpY = 0, arpPhase = 0;

        int rollRate = 0, rollRows = 0, rollCount = 0;
        int rollStartFrame = 0;

        //  Slice mapping for the waveform highlight.
        std::array<float, maxSlices + 1> settingsSlicePoints {};
        int settingsSlicePointCount = 2;
        int playingSliceOut = -1;
        float playingPositionOut = 0.0f;
        bool publishReadout = false;
    };

    using Track = std::array<Cell, lineCount>;
    using Pattern = std::array<Track, channelCount>;
    using PatternBank = std::array<Pattern, patternCount>;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void initialiseEmptyPatterns();
    void beginLine(int absoluteLine, int sampleOffset, juce::MidiBuffer& outputMidi, int framesUntilNextLine);
    void stopVoices(juce::MidiBuffer& outputMidi);
    void applyCommand(Voice& voice, const CommandCell& command);
    void renderVoice(Voice& voice, float trackGain, float& left, float& right);

    static int lineForPpq(double ppq);
    static double ppqForLine(int line);

    static void buildEqualSlicePoints(SampleSettings& settings, int sliceCount);
    static int sliceCountFromPoints(const SampleSettings& settings);

    mutable juce::SpinLock patternLock;
    PatternBank patternBank {};
    std::array<std::array<Voice, voicesPerTrack>, channelCount> voices {};
    std::array<int, channelCount> voiceCursors {};
    std::array<int, channelCount> activeMidiNotes {};
    std::atomic<int> playingLine { -1 };

    std::array<std::atomic<int>, channelCount> playingSlices {};
    std::array<std::atomic<float>, channelCount> playingPositions {};

    void ensureFormatsRegistered();
    std::once_flag formatsOnce;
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

    std::array<std::atomic<bool>, channelCount> sampleMissing {};
    std::array<juce::String, channelCount> expectedSampleNames {};

    mutable juce::SpinLock libraryLock;
    juce::File libraryFolder;

    mutable juce::SpinLock patternLockFolder;
    juce::File patternFolder;

    mutable juce::SpinLock settingsLock;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FrankensteinAudioProcessor)
};

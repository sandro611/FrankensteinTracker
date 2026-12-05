#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <memory>
#include <vector>

// FrankensteinTracker - eight sample tracks, sixteen patterns, vertical
// tracker layout. One command column per line: a command letter plus two hex
// digits, the classic tracker shape.
class FrankensteinAudioProcessor final : public juce::AudioProcessor
{
public:
    static constexpr int channelCount = 8;
    static constexpr int lineCount = 128;
    static constexpr int patternCount = 16;
    static constexpr int voicesPerTrack = 4;
    static constexpr int maxSlices = 32;

    // Tracker commands, one column per line. Each is a letter plus two hex
    // digits, the classic tracker shape: the command says what happens, and
    // the two values are its arguments.
    enum Command
    {
        CmdNone = 0,
        CmdArpeggio,    // 0xy  cycle two intervals, x then y, on this step
        CmdGlide,       // Bxx  slide pitch towards the next note
        CmdVolume,      // Cxx  set this step's level
        CmdRetrigger,   // Exy  repeat the note: x times per row, y rows
        CmdVibrato,     // 4xy  pitch modulation, speed x depth y
        CmdTremolo,     // 7xy  volume modulation, speed x depth y
        CmdOffset,      // 9xx  start playback this far into the slice
        CmdPan,         // Pxx  stereo position
        CmdJump,        // Jxx  jump to order position xx
        CmdBreak,       // Fxx  break to the next pattern after row xx
        CmdStretch,     // Txy  granular stretch: x amount, y grain size
        numCommands
    };

    struct CommandCell
    {
        int command = CmdNone;
        int valueX = 0;   // first hex digit pair
        int valueY = 0;   // second hex digit pair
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
    bool loadSample(int channel, const juce::File& file, juce::String& errorMessage, bool resetSettings);
    SampleView getSampleView(int channel) const;

    // The slice a track is currently sounding, or -1 when silent. Read by the
    // waveform view from its repaint timer.
    int getPlayingSlice(int channel) const;
    juce::String getSamplePath(int channel) const;

    // True when the project remembered a sample for this track but the audio
    // file behind it could not be found at its saved path. The name is still
    // known, so the editor can say which file is missing.
    bool isSampleMissing(int channel) const;
    juce::String getExpectedSampleName(int channel) const;

    // ---- sample library ----
    // The folder is remembered in a settings file in the per-user application
    // data directory, so it survives a reinstall and does not travel with the
    // project. Entries are the audio files directly inside it.
    static juce::File librarySettingsFile();
    juce::File getLibraryFolder() const;
    void setLibraryFolder(const juce::File& folder, bool saveToDisk);
    void restoreLibraryFolder();
    juce::StringArray getLibraryEntries() const;
    juce::File libraryEntryFile(const juce::String& name) const;
    bool loadLibraryEntry(int channel, const juce::String& name, juce::String& errorMessage);

    // Writes the track's sample into a subfolder of the library named after it,
    // plus one file per chop. Returns "<folder>|<chopCount>" on success.
    juce::String exportCurrentSample(int channel, juce::String& errorMessage);
    juce::String libraryEntryBaseName(int channel) const;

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

        // ---- tracker command state, per voice ----
        // Retrigger: repeat the note this many rows, this many times per row.
        int retriggerRate = 0;
        int retriggerRows = 0;
        int retriggerCount = 0;
        int retriggerStartFrame = 0;

        // Arpeggio: two intervals cycled on this step.
        int arpX = 0;
        int arpY = 0;
        int arpPhase = 0;
        double basePlaybackRate = 1.0;

        // Glide: slide towards this rate over the row.
        double glideTarget = 0.0;
        double glideSpeed = 0.0;

        // Vibrato and tremolo: speed and depth.
        int vibratoSpeed = 0, vibratoDepth = 0;
        int tremoloSpeed = 0, tremoloDepth = 0;
        double modulationPhase = 0.0;

        // Per-step output shaping.
        float stepGain = 1.0f;
        float pan = 0.5f;

        // Granular stretch. The read pointer walks the slice more slowly than
        // the output plays, and grains are windowed and overlapped to hide the
        // seams. stretchRatio 1.0 means no stretch; grainFrames is how much
        // source each grain reads.
        double grainReadPosition = 0.0;
        double grainStretchRatio = 1.0;
        double grainLengthFrames = 0.0;
        double grainPhase = 0.0;

        // Slice mapping for the playback readout, carried per voice so the
        // waveform highlight follows whichever voice is actually sounding.
        std::array<float, maxSlices + 1> settingsSlicePoints {};
        int settingsSlicePointCount = 0;
        int playingSliceOut = -1;
        float playingPositionOut = 0.0f;
        bool publishReadout = false;
    };

    using Track = std::array<Cell, lineCount>;
    using Pattern = std::array<Track, channelCount>;
    using PatternBank = std::array<Pattern, patternCount>;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void initialiseEmptyPatterns();
    void beginLine(int absoluteLine, int sampleOffset, juce::MidiBuffer& outputMidi);
    void stopVoices(juce::MidiBuffer& outputMidi);
    void applyCommand(Voice& voice, const CommandCell& command, int note);
    void renderVoice(Voice& voice, float trackGain, double hostSampleRate, float& left, float& right);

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

    // Set from the restored state when a track's saved sample file could not
    // be opened, and the path it was expected at.
    std::array<std::atomic<bool>, channelCount> sampleMissing {};
    std::array<juce::String, channelCount> expectedSampleNames {};

    // The chosen library folder. Guarded because the editor reads it while the
    // audio thread never touches it, but the message thread may set it during
    // a paint.
    mutable juce::SpinLock libraryLock;
    juce::File libraryFolder;

    mutable juce::SpinLock settingsLock;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FrankensteinAudioProcessor)
};

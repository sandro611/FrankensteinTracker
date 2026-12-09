#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <mutex>
#include <memory>
#include <vector>
#include "TrackerEngine.h"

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
    static constexpr int maxSlices      = 32;

    //  Ticks per line. Effects that happen part-way through a row are measured
    //  in these, so 6 gives a usable spread without being fussy.
    static constexpr int ticksPerLine = 6;

    //  The effect commands. The numbers are saved in projects and pattern files,
    //  so they only ever grow: the first six are the original effects. They
    //  must match ft::CommandId in TrackerEngine.h (Processor.cpp checks this).
    enum Command
    {
        CmdNone = 0,
        CmdPitchSlide,   // Bxy  glide to the next note on this track, x speed
        CmdVibrato,      // 4xy  x speed, y depth
        CmdArpeggio,     // 0xy  root, +x, +y semitones on successive ticks
        CmdRoll,         // Exy  repeat the note x times per row, for y rows
        CmdDelay,        // Dx   start the note x ticks into the line
        CmdCut,          // Cx   fade the note out x ticks into the line (on an empty line: note off)
        CmdSlideUp,      // 1xy  pitch up, xy/32 semitones per tick
        CmdSlideDown,    // 2xy  pitch down
        CmdTremolo,      // 7xy  x speed, y depth
        CmdVolumeSlide,  // Axy  x up, y down, per tick
        CmdPan,          // 8xy  00 left, 80 centre, FF right
        CmdSampleOffset, // 9xy  start xy/256 of the way into the slice
        CmdRetrigger,    // Rxy  restart the note every x ticks, y fades each hit
        CmdReverse,      // Fxy  00 forward, anything else backwards (stays with the note)
        CmdStretch,      // Sxy  time stretch: 00 off, FF freeze, else 2^(xy/20) (stays with the note)
        CmdStretchWindow,// Wx   stretch window 0 (46 ms) to 4 (740 ms) (stays with the note)
        CmdLevel,        // Lxy  note level, FF full (stays with the note)
        numCommands
    };

    struct CommandCell
    {
        int command = CmdNone;
        int valueX = 0;
        int valueY = 0;
        //  Optional extra controls (roll: volume step, pitch step, gate; stretch:
        //  window, start position, blur, mono). 0 always means "as before", so
        //  projects saved without them load unchanged.
        int extra1 = 0;
        int extra2 = 0;
        int extra3 = 0;
        int extra4 = 0;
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

        //  How the sample is played in time.
        //    0  original speed: pitch and tempo move together (like a record)
        //    1  keep tempo: pitch changes, the speed does not. With a sample BPM the
        //       sample follows the project tempo as well
        //    2  fit to lines: the sample region is stretched to last `fitLines` lines
        //       (0 = the whole pattern), whatever the pitch and tempo
        int timeMode = 0;
        int fitLines = 0;
        float sampleBpm = 0.0f;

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
    // Both directions are declared to the host: MIDI tracks send notes out, and REC takes notes in.
    bool acceptsMidi() const override { return true; }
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
    //  Note clipboard for the grid (Ctrl+C / Ctrl+V). It lives here rather than in
    //  the editor so it survives closing and reopening the plugin window. Not saved.
    //  Keep the plugin window above other windows (Windows). Window preference, not saved with the project.
    std::atomic<bool> alwaysOnTop { true };

    Cell clipboardCell {};
    bool hasClipboardCell = false;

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

    using Track = std::array<Cell, lineCount>;
    using Pattern = std::array<Track, channelCount>;
    using PatternBank = std::array<Pattern, patternCount>;

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void initialiseEmptyPatterns();
    void beginLine(int absoluteLine, int sampleOffset, int blockSize, juce::MidiBuffer& outputMidi, double framesPerLine);
    void stopVoices(juce::MidiBuffer& outputMidi);
    bool isTrackAudible(int channel) const;
    void beginMidiRow(int channel, const Cell& cell, int sampleOffset, juce::MidiBuffer& outputMidi);
    void midiTick(int tick, int sampleOffset, juce::MidiBuffer& outputMidi);
    void midiNoteOff(int channel, int sampleOffset, juce::MidiBuffer& outputMidi);
    void resetMidiState();

public:
    //  Removes the sample from a track (and resets its trim, slices and settings).
    void clearSample(int channel);

    //  Sends a short test note on a MIDI track's channel, to check the routing in the DAW.
    void requestTestNote(int channel) { if (channel >= 0 && channel < channelCount) testNoteRequested[static_cast<size_t>(channel)].store(true); }

    //  A track either plays its sample or sends MIDI (to the host, on its own channel).
    bool isMidiTrack(int channel) const;
    int getMidiChannel(int channel) const;

    //  Frames in one line at the project tempo (the host's, or the plugin's own), as of the
    //  last block. 0 before the first block has run.
    double getFramesPerLine() const
    {
        const auto bpm = lastBpm.load(std::memory_order_relaxed);
        return bpm > 0.0 ? getSampleRate() * 60.0 / (bpm * 4.0) : 0.0;
    }

private:
    std::atomic<double> lastBpm { 0.0 };

    static int lineForPpq(double ppq);
    static double ppqForLine(int line);

    static void buildEqualSlicePoints(SampleSettings& settings, int sliceCount);
    static int sliceCountFromPoints(const SampleSettings& settings);

    mutable juce::SpinLock patternLock;
    PatternBank patternBank {};
    //  The sample engine: one TrackEngine per track, all sharing the stretch tables.
    ft::StretchTables stretchTables;
    std::array<ft::TrackEngine, channelCount> engines;
    double lineClock = 0.0;      // samples since the current line began
    int tickIndex = 0;           // last tick fired in the current line
    bool lineActive = false;     // a line has begun since transport started
    //  What a MIDI-mode track is doing on the host's MIDI output.
    struct MidiTrackState
    {
        int activeNote = -1;       // sounding note, -1 = none
        int channel = 1;           // MIDI channel the sounding note went out on
        int velocity = 100;
        int pendingNote = -1;      // a delayed note waiting for its tick
        int pendingTick = -1;
        int cutTick = -1;          // note-off at this tick of the line
        int retrigEvery = 0;       // retrigger every n ticks (0 = off)
    };
    std::array<MidiTrackState, channelCount> midiState {};
    std::array<std::atomic<bool>, channelCount> testNoteRequested {};
    std::array<std::atomic<bool>, channelCount> engineResetRequested {};
    std::array<int, channelCount> testNoteSamplesLeft {};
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

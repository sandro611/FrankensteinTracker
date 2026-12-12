#include "Processor.h"
#include "Editor.h"

static_assert(FrankensteinAudioProcessor::maxSlices + 1 == ft::kMaxSlicePoints && FrankensteinAudioProcessor::ticksPerLine == ft::kTicksPerLine,
              "Slice and tick constants must match TrackerEngine.h");
#define FT_SAME(a, b) (static_cast<int>(FrankensteinAudioProcessor::a) == static_cast<int>(ft::b))
static_assert(FT_SAME(CmdPitchSlide, kPitchSlide) && FT_SAME(CmdVibrato, kVibrato) && FT_SAME(CmdArpeggio, kArpeggio)
              && FT_SAME(CmdRoll, kRoll) && FT_SAME(CmdDelay, kDelay) && FT_SAME(CmdCut, kCut)
              && FT_SAME(CmdSlideUp, kSlideUp) && FT_SAME(CmdSlideDown, kSlideDown) && FT_SAME(CmdTremolo, kTremolo)
              && FT_SAME(CmdVolumeSlide, kVolumeSlide) && FT_SAME(CmdPan, kPan) && FT_SAME(CmdSampleOffset, kSampleOffset)
              && FT_SAME(CmdRetrigger, kRetrigger) && FT_SAME(CmdReverse, kReverse) && FT_SAME(CmdStretch, kStretch)
              && FT_SAME(CmdStretchWindow, kStretchWindow) && FT_SAME(CmdLevel, kLevel) && FT_SAME(numCommands, kNumCommands),
              "Command numbers in Processor.h and TrackerEngine.h must agree");
#undef FT_SAME
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

struct FrankensteinAudioProcessor::Sample
{
    juce::AudioBuffer<float> audio;
    juce::String name;
    double sampleRate = 44100.0;
};

namespace
{
juce::StringArray makePatternNames()
{
    juce::StringArray names;
    for (int pattern = 0; pattern < FrankensteinAudioProcessor::patternCount; ++pattern)
        names.add(juce::String(pattern + 1).paddedLeft('0', 2));
    return names;
}

juce::StringArray makeLengthNames()
{
    return { "16 lines", "32 lines", "64 lines", "128 lines" };
}

juce::String parameterId(const juce::String& prefix, int index)
{
    return prefix + juce::String(index + 1);
}

constexpr double linesPerQuarter = 4.0;
}

//  The main stereo output carries the mix. Each track also has an output of its own
//  ("Track 1" to "Track 8") that the host can route to a mixer channel. They are declared
//  as switched on from the start: in VST3 extra buses are off unless the plugin asks for
//  them to be on, and some hosts then never offer them.
juce::AudioProcessor::BusesProperties FrankensteinAudioProcessor::makeBusesProperties()
{
    auto buses = BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true);
    for (int channel = 0; channel < channelCount; ++channel)
        buses = buses.withOutput("Track " + juce::String(channel + 1), juce::AudioChannelSet::stereo(), true);
    return buses;
}

FrankensteinAudioProcessor::FrankensteinAudioProcessor()
    : AudioProcessor(makeBusesProperties()),
      parameters(*this, nullptr, "FRANKENSTEIN", createParameterLayout())
{
    cacheParameterPointers();
    activeMidiNotes.fill(-1);
    for (int channel = 0; channel < channelCount; ++channel)
    {
        currentSamples[static_cast<size_t>(channel)].store(nullptr, std::memory_order_relaxed);
        sliceCounts[static_cast<size_t>(channel)].store(16, std::memory_order_relaxed);
        sampleMissing[static_cast<size_t>(channel)].store(false, std::memory_order_relaxed);
        expectedSampleNames[static_cast<size_t>(channel)].clear();
    }
    for (auto& settings : sampleSettings)
        buildEqualSlicePoints(settings, 16);
    initialiseEmptyPatterns();

    // The library folder is remembered across sessions and projects, so it is
    // read back at construction rather than stored in any project state.
    restoreLibraryFolder();
    restorePatternFolder();
}

FrankensteinAudioProcessor::~FrankensteinAudioProcessor() = default;

void FrankensteinAudioProcessor::ensureFormatsRegistered()
{
    std::call_once(formatsOnce, [this] { formatManager.registerBasicFormats(); });
}

juce::AudioProcessorEditor* FrankensteinAudioProcessor::createEditor()
{
    return new FrankensteinAudioProcessorEditor(*this);
}

juce::AudioProcessorValueTreeState::ParameterLayout FrankensteinAudioProcessor::createParameterLayout()
{
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> layout;

    layout.push_back(std::make_unique<AudioParameterChoice>(ParameterID { "pattern", 1 }, "Pattern", makePatternNames(), 0));
    layout.push_back(std::make_unique<AudioParameterChoice>(ParameterID { "length", 1 }, "Pattern length", makeLengthNames(), 2));
    layout.push_back(std::make_unique<AudioParameterFloat>(ParameterID { "tempo", 1 }, "Tempo", NormalisableRange<float>(40.0f, 240.0f, 0.1f), 120.0f));
    layout.push_back(std::make_unique<AudioParameterFloat>(ParameterID { "master", 1 }, "Master", NormalisableRange<float>(0.0f, 1.0f, 0.001f), 0.8f));
    layout.push_back(std::make_unique<AudioParameterBool>(ParameterID { "run", 1 }, "Run", false));
    layout.push_back(std::make_unique<AudioParameterBool>(ParameterID { "hostSync", 1 }, "Host sync", true));

    for (int channel = 0; channel < channelCount; ++channel)
    {
        layout.push_back(std::make_unique<AudioParameterFloat>(ParameterID { parameterId("volume", channel), 1 },
                                                               "Track " + String(channel + 1) + " level",
                                                               NormalisableRange<float>(0.0f, 1.0f, 0.001f), 0.85f));
        layout.push_back(std::make_unique<AudioParameterBool>(ParameterID { parameterId("mute", channel), 1 },
                                                              "Track " + String(channel + 1) + " mute", false));
        layout.push_back(std::make_unique<AudioParameterBool>(ParameterID { parameterId("direct", channel), 1 },
                                                              "Track " + String(channel + 1) + " own output only", false));
        layout.push_back(std::make_unique<AudioParameterBool>(ParameterID { parameterId("solo", channel), 1 },
                                                              "Track " + String(channel + 1) + " solo", false));
    }

    return { layout.begin(), layout.end() };
}

//  Picks up changed EQ / compressor settings on the audio thread. If the editor happens to be
//  writing them at that instant it simply tries again on the next block.
bool FrankensteinAudioProcessor::isTrackOutputActive(int channel) const
{
    const auto* bus = getBus(false, 1 + juce::jlimit(0, channelCount - 1, channel));
    return bus != nullptr && bus->isEnabled() && bus->getNumberOfChannels() > 0;
}

void FrankensteinAudioProcessor::syncTrackFx(int channel)
{
    const auto index = static_cast<size_t>(channel);
    if (!fxLock.tryEnter())
        return;

    const auto changed = fxVersion[index] != fxLocalVersion[index];
    fx::TrackFxSettings copy;
    if (changed)
    {
        copy = fxShared[index];
        fxLocalVersion[index] = fxVersion[index];
    }
    fxLock.exit();

    if (changed)
        fxUnits[index].configure(copy);
}

void FrankensteinAudioProcessor::cacheParameterPointers()
{
    auto& cache = parameterPointers;
    cache.run = parameters.getRawParameterValue("run");
    cache.hostSync = parameters.getRawParameterValue("hostSync");
    cache.master = parameters.getRawParameterValue("master");
    cache.tempo = parameters.getRawParameterValue("tempo");
    cache.pattern = parameters.getRawParameterValue("pattern");
    cache.length = parameters.getRawParameterValue("length");

    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto index = static_cast<size_t>(channel);
        cache.volume[index] = parameters.getRawParameterValue(parameterId("volume", channel));
        cache.mute[index] = parameters.getRawParameterValue(parameterId("mute", channel));
        cache.solo[index] = parameters.getRawParameterValue(parameterId("solo", channel));
        cache.direct[index] = parameters.getRawParameterValue(parameterId("direct", channel));
    }
}

juce::String FrankensteinAudioProcessor::commandName(int command)
{
    switch (command)
    {
        case CmdPitchSlide:    return "Glide to Next Note";
        case CmdVibrato:       return "Vibrato";
        case CmdArpeggio:      return "Arpeggio";
        case CmdRoll:          return "Note Roll";
        case CmdDelay:         return "Note Delay";
        case CmdCut:           return "Note Cut";
        case CmdSlideUp:       return "Slide Up";
        case CmdSlideDown:     return "Slide Down";
        case CmdTremolo:       return "Tremolo";
        case CmdVolumeSlide:   return "Volume Slide";
        case CmdPan:           return "Pan";
        case CmdSampleOffset:  return "Sample Offset";
        case CmdRetrigger:     return "Retrigger";
        case CmdReverse:       return "Reverse";
        case CmdStretch:       return "Time Stretch";
        case CmdStretchWindow: return "Stretch Window";
        case CmdLevel:         return "Note Level";
        default:               return "---";
    }
}

char FrankensteinAudioProcessor::commandLetter(int command)
{
    switch (command)
    {
        case CmdPitchSlide:    return 'B';
        case CmdVibrato:       return '4';
        case CmdArpeggio:      return '0';
        case CmdRoll:          return 'E';
        case CmdDelay:         return 'D';
        case CmdCut:           return 'C';
        case CmdSlideUp:       return '1';
        case CmdSlideDown:     return '2';
        case CmdTremolo:       return '7';
        case CmdVolumeSlide:   return 'A';
        case CmdPan:           return '8';
        case CmdSampleOffset:  return '9';
        case CmdRetrigger:     return 'R';
        case CmdReverse:       return 'F';
        case CmdStretch:       return 'S';
        case CmdStretchWindow: return 'W';
        case CmdLevel:         return 'L';
        default:               return '-';
    }
}

void FrankensteinAudioProcessor::initialiseEmptyPatterns()
{
    const juce::SpinLock::ScopedLockType lock(patternLock);
    for (auto& pattern : patternBank)
        for (auto& track : pattern)
            for (auto& cell : track)
                cell = {};
}

void FrankensteinAudioProcessor::prepareToPlay(double sampleRate, int)
{
    preparedSampleRate = juce::jmax(1.0, sampleRate);
    internalPpq = 0.0;
    lastAbsoluteLine = -1;
    lastPattern = -1;
    lastPatternLength = 0;
    playingLine.store(-1, std::memory_order_relaxed);

    // Registered lazily rather than in the constructor (that made the host's
    // plugin load slow), but never later than the first time a file is read.
    ensureFormatsRegistered();

    // The stretch tables and each track's stretcher buffers are allocated
    // here, on the host's thread, so the audio thread never allocates.
    stretchTables.prepare();
    for (auto& engine : engines)
    {
        engine.prepare(&stretchTables);
        engine.reset();
    }

    // Each track gets its EQ and compressor set up for this sample rate, and a block buffer.
    // The buffers are sized here, never on the audio thread.
    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto index = static_cast<size_t>(channel);
        fxUnits[index].prepare(preparedSampleRate);
        trackBuffers[index * 2].assign(static_cast<size_t>(maxBlockFrames), 0.0f);
        trackBuffers[index * 2 + 1].assign(static_cast<size_t>(maxBlockFrames), 0.0f);
    }
    fxLocalVersion.fill(0xFFFFFFFFu);      // forces the first block to pull the current settings

    lineClock = 0.0;
    tickIndex = 0;
    lineActive = false;
    activeMidiNotes.fill(-1);
}

void FrankensteinAudioProcessor::releaseResources()
{
    for (auto& engine : engines)
        engine.reset();

    lineActive = false;
    activeMidiNotes.fill(-1);
}

bool FrankensteinAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto output = layouts.getMainOutputChannelSet();
    if (output != juce::AudioChannelSet::mono() && output != juce::AudioChannelSet::stereo())
        return false;

    // The track outputs are off, mono or stereo.
    for (int bus = 1; bus < layouts.outputBuses.size(); ++bus)
    {
        const auto set = layouts.outputBuses[bus];
        if (!set.isDisabled() && set != juce::AudioChannelSet::mono() && set != juce::AudioChannelSet::stereo())
            return false;
    }
    return true;
}

int FrankensteinAudioProcessor::getCurrentPattern() const
{
    return juce::jlimit(0, patternCount - 1, juce::roundToInt(parameterPointers.pattern->load()));
}

int FrankensteinAudioProcessor::getPatternLength() const
{
    static constexpr int lengths[] { 16, 32, 64, 128 };
    const auto choice = juce::jlimit(0, 3, juce::roundToInt(parameterPointers.length->load()));
    return lengths[choice];
}

FrankensteinAudioProcessor::Cell FrankensteinAudioProcessor::getCell(int pattern, int channel, int line) const
{
    const juce::SpinLock::ScopedLockType lock(patternLock);
    return patternBank[static_cast<size_t>(juce::jlimit(0, patternCount - 1, pattern))]
                     [static_cast<size_t>(juce::jlimit(0, channelCount - 1, channel))]
                     [static_cast<size_t>(juce::jlimit(0, lineCount - 1, line))];
}

void FrankensteinAudioProcessor::setCell(int pattern, int channel, int line, Cell cell)
{
    if (pattern < 0 || pattern >= patternCount || channel < 0 || channel >= channelCount || line < 0 || line >= lineCount)
        return;

    cell.note = cell.note < 0 ? -1 : juce::jlimit(0, 127, cell.note);
    cell.velocity = juce::jlimit(1, 127, cell.velocity);
    cell.slice = juce::jlimit(0, 31, cell.slice);
    cell.command.command = juce::jlimit(0, numCommands - 1, cell.command.command);
    cell.command.valueX = juce::jlimit(0, 255, cell.command.valueX);
    cell.command.valueY = juce::jlimit(0, 255, cell.command.valueY);
    cell.command.extra1 = juce::jlimit(-127, 127, cell.command.extra1);
    cell.command.extra2 = juce::jlimit(-127, 127, cell.command.extra2);
    cell.command.extra3 = juce::jlimit(-127, 127, cell.command.extra3);
    cell.command.extra4 = juce::jlimit(-127, 127, cell.command.extra4);

    const juce::SpinLock::ScopedLockType lock(patternLock);
    patternBank[static_cast<size_t>(pattern)][static_cast<size_t>(channel)][static_cast<size_t>(line)] = cell;
}

void FrankensteinAudioProcessor::clearCurrentPattern()
{
    const auto pattern = getCurrentPattern();
    const juce::SpinLock::ScopedLockType lock(patternLock);
    for (auto& track : patternBank[static_cast<size_t>(pattern)])
        for (auto& cell : track)
            cell = {};
}

bool FrankensteinAudioProcessor::loadSample(int channel, const juce::File& file, juce::String& errorMessage)
{
    return loadSample(channel, file, errorMessage, true);
}

bool FrankensteinAudioProcessor::loadSample(int channel, const juce::File& file, juce::String& errorMessage,
                                            bool resetSettings)
{
    if (channel < 0 || channel >= channelCount || !file.existsAsFile())
    {
        errorMessage = "Choose an existing audio file.";
        return false;
    }

    // Hosts usually restore state BEFORE prepareToPlay, so the readers cannot
    // be left for prepareToPlay to register or a restored sample never loads.
    ensureFormatsRegistered();
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (reader == nullptr)
    {
        errorMessage = "This audio format could not be opened.";
        return false;
    }

    constexpr juce::int64 maximumFrames = 16000000;
    if (reader->lengthInSamples <= 0 || reader->lengthInSamples > maximumFrames)
    {
        errorMessage = "Sample is empty or longer than the 16-million-frame limit.";
        return false;
    }

    const auto numSamples = static_cast<int>(reader->lengthInSamples);
    auto sample = std::make_unique<Sample>();
    sample->audio.setSize(2, numSamples, false, false, true);
    sample->sampleRate = reader->sampleRate;
    sample->name = file.getFileName();
    reader->read(&sample->audio, 0, numSamples, 0, true, true);
    if (reader->numChannels < 2)
        sample->audio.copyFrom(1, 0, sample->audio, 0, 0, numSamples);

    if (const auto settings = getSampleSettings(channel); settings.normalize)
    {
        const auto peak = sample->audio.getMagnitude(0, numSamples);
        if (peak > 0.0f)
            sample->audio.applyGain(0, numSamples, 1.0f / peak);
    }

    auto* samplePointer = sample.get();
    {
        const juce::SpinLock::ScopedLockType lock(sampleLock);
        sampleStorage.push_back(std::move(sample));
        samplePaths[static_cast<size_t>(channel)] = file.getFullPathName();
        currentSamples[static_cast<size_t>(channel)].store(samplePointer, std::memory_order_release);
    }

    sampleMissing[static_cast<size_t>(channel)].store(false, std::memory_order_relaxed);
    expectedSampleNames[static_cast<size_t>(channel)].clear();

    // A fresh load resets the trim, fades and slice layout for the new file.
    // Restoring saved state supplies its own settings instead, so this is
    // skipped - otherwise the load wipes them and the sample comes back bare.
    if (resetSettings)
    {
        const juce::SpinLock::ScopedLockType lock(settingsLock);
        auto& settings = sampleSettings[static_cast<size_t>(channel)];
        const auto sliceCount = juce::jmax(1, sliceCountFromPoints(settings));
        settings.startFrame = 0;
        settings.endFrame = numSamples;
        settings.gain = 1.0f;
        settings.fadeInFrames = 0.0f;
        settings.fadeOutFrames = 0.0f;
        settings.reverse = false;
        buildEqualSlicePoints(settings, sliceCount);
        sliceCounts[static_cast<size_t>(channel)].store(sliceCount, std::memory_order_relaxed);
    }

    errorMessage.clear();
    return true;
}

void FrankensteinAudioProcessor::clearSample(int channel)
{
    if (channel < 0 || channel >= channelCount)
        return;

    const auto index = static_cast<size_t>(channel);
    {
        // The audio itself stays alive in sampleStorage: a note that is sounding right now
        // may still be reading it. Only the track's pointer to it goes.
        const juce::SpinLock::ScopedLockType lock(sampleLock);
        currentSamples[index].store(nullptr, std::memory_order_release);
        samplePaths[index].clear();
    }

    sampleMissing[index].store(false, std::memory_order_relaxed);
    expectedSampleNames[index].clear();

    {
        const juce::SpinLock::ScopedLockType lock(settingsLock);
        SampleSettings fresh;
        buildEqualSlicePoints(fresh, 1);
        sampleSettings[index] = fresh;
        sliceCounts[index].store(1, std::memory_order_relaxed);
    }

    // The audio thread owns the engines, so it is asked to silence the track.
    engineResetRequested[index].store(true);
}

void FrankensteinAudioProcessor::copyScope(int channel, float* destination, int count) const
{
    count = juce::jlimit(1, scopeSize, count);
    if (channel < 0 || channel >= channelCount)
    {
        std::fill(destination, destination + count, 0.0f);
        return;
    }

    const auto index = static_cast<size_t>(channel);
    const auto end = scopePublished[index].load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i)
        destination[i] = scopeRing[index][static_cast<size_t>((end - count + i) & (scopeSize - 1))];
}

FrankensteinAudioProcessor::SampleView FrankensteinAudioProcessor::getSampleView(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return {};

    auto* sample = currentSamples[static_cast<size_t>(channel)].load(std::memory_order_acquire);
    if (sample == nullptr)
        return {};

    SampleView view;
    view.buffer = &sample->audio;
    view.name = sample->name;
    view.sampleRate = sample->sampleRate;
    view.sliceCount = getSliceCount(channel);
    view.settings = getSampleSettings(channel);
    view.playingSlice = getPlayingSlice(channel);
    view.playingPosition = playingPositions[static_cast<size_t>(channel)].load(std::memory_order_relaxed);
    return view;
}

int FrankensteinAudioProcessor::getPlayingSlice(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return -1;
    return playingSlices[static_cast<size_t>(channel)].load(std::memory_order_relaxed);
}

bool FrankensteinAudioProcessor::isSampleMissing(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return false;
    return sampleMissing[static_cast<size_t>(channel)].load(std::memory_order_relaxed);
}

juce::String FrankensteinAudioProcessor::getExpectedSampleName(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return {};
    const auto& full = expectedSampleNames[static_cast<size_t>(channel)];
    return full.isNotEmpty() ? juce::File(full).getFileName() : juce::String();
}

juce::String FrankensteinAudioProcessor::getSamplePath(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return {};
    const juce::SpinLock::ScopedLockType lock(sampleLock);
    return samplePaths[static_cast<size_t>(channel)];
}

// ---- sample library -------------------------------------------------------

// The library folder is remembered in a small settings file in the per-user
// application data directory, not in the project. That way it survives a
// reinstall and does not travel with a project.
juce::File FrankensteinAudioProcessor::librarySettingsFile()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
             .getChildFile("FrankensteinTracker")
             .getChildFile("library.txt");
}

juce::File FrankensteinAudioProcessor::getLibraryFolder() const
{
    const juce::SpinLock::ScopedLockType lock(libraryLock);
    return libraryFolder;
}

void FrankensteinAudioProcessor::setLibraryFolder(const juce::File& folder, bool saveToDisk)
{
    {
        const juce::SpinLock::ScopedLockType lock(libraryLock);
        libraryFolder = folder;
    }

    if (saveToDisk && folder.isDirectory())
    {
        const auto settings = librarySettingsFile();
        settings.getParentDirectory().createDirectory();
        settings.replaceWithText(folder.getFullPathName());
    }
}

void FrankensteinAudioProcessor::restoreLibraryFolder()
{
    const auto settings = librarySettingsFile();
    if (!settings.existsAsFile())
        return;

    const juce::File saved(settings.loadFileAsString().trim());
    if (saved.isDirectory())
        setLibraryFolder(saved, false);
}

juce::StringArray FrankensteinAudioProcessor::getLibraryEntries() const
{
    const auto folder = getLibraryFolder();
    if (!folder.isDirectory())
        return {};

    // One level deep, audio files only. A sort keeps the list stable between
    // opens, which matters when you are picking by name.
    juce::StringArray entries;
    for (const auto& item : juce::RangedDirectoryIterator(folder, false, "*.wav;*.aif;*.aiff;*.flac;*.ogg",
                                                          juce::File::findFiles))
        entries.add(item.getFile().getFileName());

    entries.sort(true);
    return entries;
}

juce::File FrankensteinAudioProcessor::libraryEntryFile(const juce::String& name) const
{
    const auto folder = getLibraryFolder();
    if (!folder.isDirectory() || name.isEmpty())
        return {};
    return folder.getChildFile(name);
}

bool FrankensteinAudioProcessor::loadLibraryEntry(int channel, const juce::String& name, juce::String& errorMessage)
{
    const auto file = libraryEntryFile(name);
    if (!file.existsAsFile())
    {
        errorMessage = "That file is no longer in the library folder.";
        return false;
    }

    return loadSample(channel, file, errorMessage);
}

juce::String FrankensteinAudioProcessor::exportCurrentSample(int channel, juce::String& errorMessage)
{
    if (channel < 0 || channel >= channelCount)
    {
        errorMessage = "No track selected.";
        return {};
    }

    // Writing into a subfolder named after the sample keeps the whole sample
    // and its chops together, inside the folder the user chose.
    const auto baseName = libraryEntryBaseName(channel);
    if (baseName.isEmpty())
    {
        errorMessage = "Load a sample into this track first.";
        return {};
    }

    const auto folder = getLibraryFolder();
    if (!folder.isDirectory())
    {
        errorMessage = "Choose a library folder first.";
        return {};
    }

    const auto target = folder.getChildFile(baseName);
    if (!target.createDirectory())
    {
        errorMessage = "The chops folder could not be created.";
        return {};
    }

    const juce::SpinLock::ScopedLockType lock(sampleLock);
    auto* sample = currentSamples[static_cast<size_t>(channel)].load(std::memory_order_acquire);
    if (sample == nullptr || sample->audio.getNumSamples() <= 0)
    {
        errorMessage = "Load a sample into this track first.";
        return {};
    }

    const auto settings = getSampleSettings(channel);
    const auto totalFrames = sample->audio.getNumSamples();
    const auto regionStart = juce::jlimit(0, totalFrames - 1, settings.startFrame);
    const auto regionEnd = juce::jlimit(regionStart + 1, totalFrames,
                                        settings.endFrame > 0 ? settings.endFrame : totalFrames);
    const auto regionLength = static_cast<float>(regionEnd - regionStart);
    const auto sliceCount = juce::jmax(1, settings.slicePointCount - 1);

    // 1. the whole sample, trimmed region and all.
    {
        const auto fullFile = target.getChildFile(baseName + ".wav");
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(
            wav.createWriterFor(new juce::FileOutputStream(fullFile), sample->sampleRate, 2, 24, {}, 0));
        if (writer == nullptr)
        {
            errorMessage = "The sample could not be written.";
            return {};
        }

        juce::AudioBuffer<float> region(2, regionEnd - regionStart);
        region.copyFrom(0, 0, sample->audio, 0, regionStart, regionEnd - regionStart);
        region.copyFrom(1, 0, sample->audio, 1, regionStart, regionEnd - regionStart);
        writer->writeFromAudioSampleBuffer(region, 0, region.getNumSamples());
        writer.reset();
    }

    // 2. one file per slice, cut at the slice points so each chop is a real
    //    file that can go into any other DAW.
    int written = 0;
    for (int slice = 0; slice < sliceCount; ++slice)
    {
        const auto startFraction = settings.slicePoints[static_cast<size_t>(slice)];
        const auto endFraction = settings.slicePoints[static_cast<size_t>(slice + 1)];
        auto start = regionStart + juce::roundToInt(startFraction * regionLength);
        auto end = regionStart + juce::roundToInt(endFraction * regionLength);
        start = juce::jlimit(regionStart, regionEnd - 1, start);
        end = juce::jlimit(start + 1, regionEnd, end);
        if (end <= start)
            continue;

        const auto chopName = baseName + "_chop" + juce::String(slice + 1).paddedLeft('0', 2) + ".wav";
        const auto chopFile = target.getChildFile(chopName);

        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(
            wav.createWriterFor(new juce::FileOutputStream(chopFile), sample->sampleRate, 2, 24, {}, 0));
        if (writer == nullptr)
            continue;

        juce::AudioBuffer<float> chop(2, end - start);
        chop.copyFrom(0, 0, sample->audio, 0, start, end - start);
        chop.copyFrom(1, 0, sample->audio, 1, start, end - start);
        writer->writeFromAudioSampleBuffer(chop, 0, chop.getNumSamples());
        writer.reset();
        ++written;
    }

    errorMessage.clear();
    return target.getFullPathName() + "|" + juce::String(written);
}

// A safe base name for the export folder: the sample's own name without its
// extension, with anything that cannot go in a path replaced.
juce::String FrankensteinAudioProcessor::libraryEntryBaseName(int channel) const
{
    auto name = getSamplePath(channel);
    if (name.isEmpty())
    {
        const auto view = getSampleView(channel);
        name = view.name;
    }
    if (name.isEmpty())
        return {};

    auto base = juce::File(name).getFileNameWithoutExtension();
    if (base.isEmpty())
        base = "sample";

    return juce::File::createLegalFileName(base);
}

//  ---- pattern files -------------------------------------------------------

//  A pattern written to disk, so it survives a host that does not ask this
//  plugin to save more than once. The file is plain text: one line per
//  non-empty cell, then the track settings. Easy to read, easy to diff.
juce::File FrankensteinAudioProcessor::patternFolderSettingsFile()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
             .getChildFile("FrankensteinTracker")
             .getChildFile("patterns.txt");
}

juce::File FrankensteinAudioProcessor::getPatternFolder() const
{
    const juce::SpinLock::ScopedLockType lock(patternLockFolder);
    return patternFolder;
}

void FrankensteinAudioProcessor::setPatternFolder(const juce::File& folder, bool saveToDisk)
{
    {
        const juce::SpinLock::ScopedLockType lock(patternLockFolder);
        patternFolder = folder;
    }

    if (saveToDisk && folder.isDirectory())
    {
        const auto settings = patternFolderSettingsFile();
        settings.getParentDirectory().createDirectory();
        settings.replaceWithText(folder.getFullPathName());
    }
}

void FrankensteinAudioProcessor::restorePatternFolder()
{
    const auto settings = patternFolderSettingsFile();
    if (!settings.existsAsFile())
        return;

    const juce::File saved(settings.loadFileAsString().trim());
    if (saved.isDirectory())
        setPatternFolder(saved, false);
}

juce::String FrankensteinAudioProcessor::savePatternToFile(const juce::String& name, juce::String& errorMessage)
{
    const auto folder = getPatternFolder();
    if (!folder.isDirectory())
    {
        errorMessage = "Choose a folder for pattern files first.";
        return {};
    }

    auto base = name.trim();
    if (base.isEmpty())
        base = "pattern";
    base = juce::File::createLegalFileName(base);

    const auto file = folder.getChildFile(base + ".fpat");
    juce::StringArray lines;

    //  Header: the pattern number, the length and the slice count so a load
    //  knows what it is getting.
    lines.add("FT2PATTERN 1");
    lines.add("pattern=" + juce::String(getCurrentPattern()));
    lines.add("length=" + juce::String(getPatternLength()));

    {
        const juce::SpinLock::ScopedLockType lock(patternLock);
        for (int p = 0; p < patternCount; ++p)
            for (int t = 0; t < channelCount; ++t)
                for (int l = 0; l < lineCount; ++l)
                {
                    const auto& cell = patternBank[static_cast<size_t>(p)]
                                                  [static_cast<size_t>(t)]
                                                  [static_cast<size_t>(l)];
                    if (cell.note < 0 && cell.command.command == CmdNone)
                        continue;

                    lines.add("cell=" + juce::String(p) + "," + juce::String(t) + "," + juce::String(l)
                              + "," + juce::String(cell.note) + "," + juce::String(cell.velocity)
                              + "," + juce::String(cell.slice) + "," + juce::String(cell.command.command)
                              + "," + juce::String(cell.command.valueX) + "," + juce::String(cell.command.valueY)
                              + "," + juce::String(cell.command.extra1) + "," + juce::String(cell.command.extra2)
                              + "," + juce::String(cell.command.extra3) + "," + juce::String(cell.command.extra4));
                }
    }

    //  Track settings, so a load brings back the trim, slices and loop flag too.
    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto settings = getSampleSettings(channel);
        juce::String points;
        for (int i = 0; i < settings.slicePointCount; ++i)
            points << juce::String(settings.slicePoints[static_cast<size_t>(i)], 6) << ",";

        lines.add("track=" + juce::String(channel)
                  + "," + getSamplePath(channel)
                  + "," + juce::String(settings.startFrame)
                  + "," + juce::String(settings.endFrame)
                  + "," + juce::String(settings.gain)
                  + "," + juce::String(settings.fadeInFrames)
                  + "," + juce::String(settings.fadeOutFrames)
                  + "," + juce::String(settings.reverse ? 1 : 0)
                  + "," + juce::String(settings.loopSlices ? 1 : 0)
                  + "," + points);
    }

    if (!file.replaceWithText(lines.joinIntoString("\n")))
    {
        errorMessage = "The pattern file could not be written.";
        return {};
    }

    errorMessage.clear();
    return file.getFullPathName();
}

bool FrankensteinAudioProcessor::loadPatternFromFile(const juce::File& file, juce::String& errorMessage)
{
    if (!file.existsAsFile())
    {
        errorMessage = "That pattern file is not there.";
        return false;
    }

    const auto lines = juce::StringArray::fromLines(file.loadFileAsString());
    if (lines.isEmpty() || !lines[0].startsWith("FT2PATTERN"))
    {
        errorMessage = "That is not a pattern file for this plugin.";
        return false;
    }

    //  Collect first, then apply, so a half-read file cannot leave the pattern
    //  in a worse state than it started.
    juce::StringArray cellLines, trackLines;
    int savedPattern = -1, savedLength = 0;

    for (const auto& line : lines)
    {
        if (line.startsWith("pattern="))
            savedPattern = line.fromFirstOccurrenceOf("pattern=", false, false).getIntValue();
        else if (line.startsWith("length="))
            savedLength = line.fromFirstOccurrenceOf("length=", false, false).getIntValue();
        else if (line.startsWith("cell="))
            cellLines.add(line.fromFirstOccurrenceOf("cell=", false, false));
        else if (line.startsWith("track="))
            trackLines.add(line.fromFirstOccurrenceOf("track=", false, false));
    }

    {
        const juce::SpinLock::ScopedLockType lock(patternLock);
        for (auto& pattern : patternBank)
            for (auto& track : pattern)
                for (auto& cell : track)
                    cell = {};

        for (const auto& entry : cellLines)
        {
            auto f = juce::StringArray::fromTokens(entry, ",", "");
            if (f.size() < 9)
                continue;

            const auto p = f[0].getIntValue(), t = f[1].getIntValue(), l = f[2].getIntValue();
            if (p < 0 || p >= patternCount || t < 0 || t >= channelCount || l < 0 || l >= lineCount)
                continue;

            Cell cell;
            cell.note = f[3].getIntValue();
            cell.velocity = f[4].getIntValue();
            cell.slice = f[5].getIntValue();
            cell.command.command = juce::jlimit(0, numCommands - 1, f[6].getIntValue());
            cell.command.valueX = f[7].getIntValue();
            cell.command.valueY = f[8].getIntValue();
            if (f.size() >= 13)
            {
                cell.command.extra1 = juce::jlimit(-127, 127, f[9].getIntValue());
                cell.command.extra2 = juce::jlimit(-127, 127, f[10].getIntValue());
                cell.command.extra3 = juce::jlimit(-127, 127, f[11].getIntValue());
                cell.command.extra4 = juce::jlimit(-127, 127, f[12].getIntValue());
            }
            patternBank[static_cast<size_t>(p)][static_cast<size_t>(t)][static_cast<size_t>(l)] = cell;
        }
    }

    //  Track settings, applied after any sample is loaded so nothing resets them.
    for (const auto& entry : trackLines)
    {
        auto f = juce::StringArray::fromTokens(entry, ",", "");
        if (f.size() < 10)
            continue;

        const auto channel = f[0].getIntValue();
        if (channel < 0 || channel >= channelCount)
            continue;

        SampleSettings settings;
        const juce::File sampleFile(f[1]);
        if (f[1].isNotEmpty() && sampleFile.existsAsFile())
        {
            juce::String error;
            loadSample(channel, sampleFile, error, false);
        }

        settings.startFrame = f[2].getIntValue();
        settings.endFrame = f[3].getIntValue();
        settings.gain = f[4].getFloatValue();
        settings.fadeInFrames = f[5].getFloatValue();
        settings.fadeOutFrames = f[6].getFloatValue();
        settings.reverse = f[7].getIntValue() != 0;
        settings.loopSlices = f[8].getIntValue() != 0;

        auto points = juce::StringArray::fromTokens(f[9], ",", "");
        settings.slicePointCount = juce::jlimit(2, maxSlices + 1, points.size());
        for (int i = 0; i < settings.slicePointCount && i < points.size(); ++i)
            settings.slicePoints[static_cast<size_t>(i)] = points[i].getFloatValue();
        settings.slicePoints[0] = 0.0f;
        settings.slicePoints[static_cast<size_t>(settings.slicePointCount - 1)] = 1.0f;

        setSampleSettings(channel, settings);
    }

    //  Put the transport back where it was.
    if (savedPattern >= 0 && savedPattern < patternCount)
        if (auto* p = parameters.getParameter("pattern"))
            p->setValueNotifyingHost(static_cast<float>(savedPattern)
                                     / static_cast<float>(patternCount - 1));

    if (savedLength > 0)
        if (auto* p = parameters.getParameter("length"))
        {
            static constexpr int lengths[] { 16, 32, 64, 128 };
            for (int i = 0; i < 4; ++i)
                if (lengths[i] == savedLength)
                    p->setValueNotifyingHost(static_cast<float>(i) / 3.0f);
        }

    errorMessage.clear();
    return true;
}

juce::StringArray FrankensteinAudioProcessor::getPatternFileNames() const
{
    const auto folder = getPatternFolder();
    if (!folder.isDirectory())
        return {};

    juce::StringArray names;
    for (const auto& item : juce::RangedDirectoryIterator(folder, false, "*.fpat", juce::File::findFiles))
        names.add(item.getFile().getFileNameWithoutExtension());

    names.sort(true);
    return names;
}

void FrankensteinAudioProcessor::buildEqualSlicePoints(SampleSettings& settings, int sliceCount)
{
    sliceCount = juce::jlimit(1, maxSlices, sliceCount);
    settings.slicePointCount = sliceCount + 1;
    for (int i = 0; i <= sliceCount; ++i)
        settings.slicePoints[static_cast<size_t>(i)] = static_cast<float>(i) / static_cast<float>(sliceCount);
    settings.slicePoints[0] = 0.0f;
    settings.slicePoints[static_cast<size_t>(sliceCount)] = 1.0f;
}

int FrankensteinAudioProcessor::sliceCountFromPoints(const SampleSettings& settings)
{
    return juce::jlimit(1, maxSlices, settings.slicePointCount - 1);
}

void FrankensteinAudioProcessor::setSliceCount(int channel, int count)
{
    if (channel < 0 || channel >= channelCount)
        return;

    static constexpr int choices[] { 1, 2, 4, 8, 16, 32 };
    auto closest = choices[0];
    for (const auto choice : choices)
        if (std::abs(choice - count) < std::abs(closest - count))
            closest = choice;

    {
        const juce::SpinLock::ScopedLockType lock(settingsLock);
        buildEqualSlicePoints(sampleSettings[static_cast<size_t>(channel)], closest);
    }
    sliceCounts[static_cast<size_t>(channel)].store(closest, std::memory_order_relaxed);
}

int FrankensteinAudioProcessor::getSliceCount(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return 1;
    return sliceCounts[static_cast<size_t>(channel)].load(std::memory_order_relaxed);
}

bool FrankensteinAudioProcessor::setSlicePoint(int channel, int index, float fraction)
{
    if (channel < 0 || channel >= channelCount)
        return false;

    const juce::SpinLock::ScopedLockType lock(settingsLock);
    auto& settings = sampleSettings[static_cast<size_t>(channel)];
    if (index <= 0 || index >= settings.slicePointCount - 1)
        return false;

    const auto lower = settings.slicePoints[static_cast<size_t>(index - 1)] + 0.001f;
    const auto upper = settings.slicePoints[static_cast<size_t>(index + 1)] - 0.001f;
    if (upper <= lower)
        return false;

    settings.slicePoints[static_cast<size_t>(index)] = juce::jlimit(lower, upper, fraction);
    return true;
}

float FrankensteinAudioProcessor::getSlicePoint(int channel, int index) const
{
    if (channel < 0 || channel >= channelCount)
        return 0.0f;

    const juce::SpinLock::ScopedLockType lock(settingsLock);
    const auto& settings = sampleSettings[static_cast<size_t>(channel)];
    if (index < 0 || index >= settings.slicePointCount)
        return 0.0f;
    return settings.slicePoints[static_cast<size_t>(index)];
}

FrankensteinAudioProcessor::SampleSettings FrankensteinAudioProcessor::getSampleSettings(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return {};

    const juce::SpinLock::ScopedLockType lock(settingsLock);
    return sampleSettings[static_cast<size_t>(channel)];
}

void FrankensteinAudioProcessor::setSampleSettings(int channel, SampleSettings settings)
{
    if (channel < 0 || channel >= channelCount)
        return;

    auto* sample = currentSamples[static_cast<size_t>(channel)].load(std::memory_order_acquire);
    const auto totalFrames = sample != nullptr ? sample->audio.getNumSamples() : 0;

    if (totalFrames > 0)
    {
        settings.endFrame = settings.endFrame > 0 ? settings.endFrame : totalFrames;
        settings.endFrame = juce::jlimit(1, totalFrames, settings.endFrame);
        settings.startFrame = juce::jlimit(0, settings.endFrame - 1, settings.startFrame);
        const auto region = static_cast<float>(settings.endFrame - settings.startFrame);
        settings.fadeInFrames = juce::jlimit(0.0f, region, settings.fadeInFrames);
        settings.fadeOutFrames = juce::jlimit(0.0f, region, settings.fadeOutFrames);
    }
    settings.gain = juce::jlimit(0.0f, 4.0f, settings.gain);
    settings.tuneSemitones = juce::jlimit(-24, 24, settings.tuneSemitones);
    settings.tuneCents = juce::jlimit(-100, 100, settings.tuneCents);
    settings.timeMode = juce::jlimit(0, 2, settings.timeMode);
    settings.fitLines = juce::jlimit(0, 256, settings.fitLines);
    settings.sampleBpm = juce::jlimit(0.0f, 400.0f, settings.sampleBpm);
    settings.slicePointCount = juce::jlimit(2, maxSlices + 1, settings.slicePointCount);
    for (int i = 0; i < settings.slicePointCount; ++i)
        settings.slicePoints[static_cast<size_t>(i)] = juce::jlimit(0.0f, 1.0f, settings.slicePoints[static_cast<size_t>(i)]);
    settings.slicePoints[0] = 0.0f;
    settings.slicePoints[static_cast<size_t>(settings.slicePointCount - 1)] = 1.0f;

    {
        const juce::SpinLock::ScopedLockType lock(settingsLock);
        sampleSettings[static_cast<size_t>(channel)] = settings;
    }
    sliceCounts[static_cast<size_t>(channel)].store(sliceCountFromPoints(settings), std::memory_order_relaxed);
}

void FrankensteinAudioProcessor::normaliseSample(int channel)
{
    if (channel < 0 || channel >= channelCount)
        return;

    auto settings = getSampleSettings(channel);
    settings.normalize = !settings.normalize;

    if (settings.normalize)
    {
        const juce::SpinLock::ScopedLockType lock(sampleLock);
        if (auto* sample = currentSamples[static_cast<size_t>(channel)].load(std::memory_order_acquire))
        {
            const auto frames = sample->audio.getNumSamples();
            const auto peak = frames > 0 ? sample->audio.getMagnitude(0, frames) : 0.0f;
            if (peak > 0.0f)
                sample->audio.applyGain(0, frames, 1.0f / peak);
        }
    }

    setSampleSettings(channel, settings);
}

void FrankensteinAudioProcessor::reverseSample(int channel)
{
    if (channel < 0 || channel >= channelCount)
        return;

    const juce::SpinLock::ScopedLockType lock(settingsLock);
    auto& settings = sampleSettings[static_cast<size_t>(channel)];
    settings.reverse = !settings.reverse;

    const auto first = settings.slicePoints[0];
    const auto last = settings.slicePoints[static_cast<size_t>(settings.slicePointCount - 1)];
    for (int i = 0; i < settings.slicePointCount; ++i)
        settings.slicePoints[static_cast<size_t>(i)] = (first + last) - settings.slicePoints[static_cast<size_t>(i)];

    for (int i = 0; i < settings.slicePointCount / 2; ++i)
        std::swap(settings.slicePoints[static_cast<size_t>(i)],
                  settings.slicePoints[static_cast<size_t>(settings.slicePointCount - 1 - i)]);
}

void FrankensteinAudioProcessor::clearTrim(int channel)
{
    if (channel < 0 || channel >= channelCount)
        return;

    auto* sample = currentSamples[static_cast<size_t>(channel)].load(std::memory_order_acquire);
    auto settings = getSampleSettings(channel);
    settings.startFrame = 0;
    settings.endFrame = sample != nullptr ? sample->audio.getNumSamples() : 0;
    settings.fadeInFrames = 0.0f;
    settings.fadeOutFrames = 0.0f;
    setSampleSettings(channel, settings);
}

int FrankensteinAudioProcessor::lineForPpq(double ppq)
{
    return static_cast<int>(std::floor(ppq * linesPerQuarter + 1.0e-9));
}

double FrankensteinAudioProcessor::ppqForLine(int line)
{
    return static_cast<double>(line) / linesPerQuarter;
}

//  A track is heard unless it is muted, or some track is soloed and it is not that one.
bool FrankensteinAudioProcessor::isTrackAudible(int channel) const
{
    const auto index = static_cast<size_t>(channel);
    if (parameterPointers.mute[index]->load() > 0.5f)
        return false;

    auto anySolo = false;
    for (const auto* solo : parameterPointers.solo)
        if (solo->load() > 0.5f)
            anySolo = true;

    return !anySolo || parameterPointers.solo[index]->load() > 0.5f;
}

void FrankensteinAudioProcessor::beginLine(int absoluteLine, int sampleOffset, int blockFrames,
                                           juce::MidiBuffer& outputMidi, double framesPerLine)
{
    const auto patternIndex = getCurrentPattern();
    const auto length = getPatternLength();
    const auto line = ((absoluteLine % length) + length) % length;
    const auto framesPerTick = framesPerLine / static_cast<double>(ft::kTicksPerLine);

    {
        const juce::SpinLock::ScopedLockType lock(patternLock);
        for (int channel = 0; channel < channelCount; ++channel)
            lineSnapshot[static_cast<size_t>(channel)] = patternBank[static_cast<size_t>(patternIndex)]
                                                                    [static_cast<size_t>(channel)]
                                                                    [static_cast<size_t>(line)];
    }

    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto trackIndex = static_cast<size_t>(channel);
        const auto cell = lineSnapshot[trackIndex];
        const auto muted = !isTrackAudible(channel);
        const auto command = cell.command.command;
        const auto x = juce::jlimit(0, 15, cell.command.valueX);
        const auto y = juce::jlimit(0, 15, cell.command.valueY);

        if (activeMidiNotes[trackIndex] >= 0)
        {
            outputMidi.addEvent(juce::MidiMessage::noteOff(channel + 1, activeMidiNotes[trackIndex]), sampleOffset);
            activeMidiNotes[trackIndex] = -1;
        }

        //  A note on a muted track is not played, but a command still reaches
        //  the sound already running, so the track state stays in step.
        const auto playsNote = cell.note >= 0 && !muted;

        if (playsNote)
        {
            //  The MIDI note fires at the delayed tick, so what you hear and what
            //  the host records agree with the audio.
            const auto delayTicks = command == CmdDelay ? juce::jlimit(0, ft::kTicksPerLine - 1, x) : 0;
            const auto midiOffset = juce::jlimit(0, juce::jmax(0, blockFrames - 1),
                                                 sampleOffset + juce::roundToInt(delayTicks * framesPerTick));

            outputMidi.addEvent(juce::MidiMessage::noteOn(channel + 1, cell.note,
                                                          static_cast<juce::uint8>(cell.velocity)), midiOffset);
            activeMidiNotes[trackIndex] = cell.note;
        }

        auto& engine = engines[trackIndex];
        ft::NoteParams params;
        auto hasNote = false;

        auto* sample = currentSamples[trackIndex].load(std::memory_order_acquire);
        auto settings = getSampleSettings(channel);

        if (playsNote && sample != nullptr && sample->audio.getNumSamples() > 0)
        {
            const auto totalFrames = sample->audio.getNumSamples();
            const auto sliceCount = juce::jmax(1, settings.slicePointCount - 1);
            const auto slice = juce::jlimit(0, sliceCount - 1, cell.slice);

            const auto regionStart = juce::jlimit(0, totalFrames - 1, settings.startFrame);
            const auto regionEnd = juce::jlimit(regionStart + 1, totalFrames,
                                                settings.endFrame > 0 ? settings.endFrame : totalFrames);
            const auto regionLength = static_cast<float>(regionEnd - regionStart);

            auto start = regionStart + juce::roundToInt(settings.slicePoints[static_cast<size_t>(slice)] * regionLength);
            auto end = regionStart + juce::roundToInt(settings.slicePoints[static_cast<size_t>(slice + 1)] * regionLength);
            start = juce::jlimit(regionStart, regionEnd - 1, start);
            end = juce::jlimit(start + 1, regionEnd, end);

            if (end > start)
            {
                params.src.left = sample->audio.getReadPointer(0);
                params.src.right = sample->audio.getReadPointer(1);
                params.src.frames = totalFrames;
                params.src.sampleRate = sample->sampleRate;
                params.regionStart = regionStart;
                params.regionEnd = regionEnd;
                params.sliceStart = start;
                params.sliceEnd = end;
                params.gain = settings.gain;
                params.fadeIn = settings.fadeInFrames;
                params.fadeOut = settings.fadeOutFrames;
                params.velocity = static_cast<float>(cell.velocity) / 127.0f;
                params.loop = settings.loopSlices;
                params.reverse = settings.reverse;
                params.hostSampleRate = preparedSampleRate;
                params.pitchSemis = static_cast<double>(cell.note - 60 + settings.tuneSemitones)
                                  + static_cast<double>(settings.tuneCents) / 100.0;
                params.timeMode = settings.timeMode;
                params.fitLines = settings.fitLines > 0 ? settings.fitLines : length;
                params.sampleBpm = static_cast<double>(settings.sampleBpm);
                params.slicePoints = settings.slicePoints;
                params.slicePointCount = settings.slicePointCount;
                hasNote = true;
            }
        }

        //  Glide runs to the next note on this track, wherever it sits.
        auto glideTarget = 0.0;
        auto hasGlide = false;
        if (command == CmdPitchSlide)
        {
            for (int look = 1; look <= length; ++look)
            {
                const auto probe = (line + look) % length;
                const auto probeCell = getCell(patternIndex, channel, probe);
                if (probeCell.note >= 0)
                {
                    glideTarget = static_cast<double>(probeCell.note - 60 + settings.tuneSemitones)
                                + static_cast<double>(settings.tuneCents) / 100.0;
                    hasGlide = true;
                    break;
                }
            }
        }

        //  A note that cannot sound (no sample loaded) still ends the old one.
        if (cell.note >= 0 && !hasNote)
            engine.cutCurrent();

        ft::CommandExtras extras;
        extras.e1 = cell.command.extra1;
        extras.e2 = cell.command.extra2;
        extras.e3 = cell.command.extra3;
        extras.e4 = cell.command.extra4;

        engine.setTiming(framesPerLine);
        engine.processRow(hasNote, params, command, x, y, extras, framesPerLine, glideTarget, hasGlide);
        engine.tick(0);
    }

    lineClock = 0.0;
    tickIndex = 0;
    lineActive = true;
    playingLine.store(line, std::memory_order_relaxed);
}

void FrankensteinAudioProcessor::stopVoices(juce::MidiBuffer& outputMidi)
{
    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto index = static_cast<size_t>(channel);
        if (activeMidiNotes[index] >= 0)
            outputMidi.addEvent(juce::MidiMessage::noteOff(channel + 1, activeMidiNotes[index]), 0);
        activeMidiNotes[index] = -1;
        engines[index].reset();
    }
    lastAbsoluteLine = -1;
    lineActive = false;
    playingLine.store(-1, std::memory_order_relaxed);
    for (int channel = 0; channel < channelCount; ++channel)
        playingSlices[static_cast<size_t>(channel)].store(-1, std::memory_order_relaxed);
}

//  The end of a block: each track's collected audio goes through its own effects, feeds the
//  oscilloscope, and is sent to its own output (if the host uses it) and to the main mix.
void FrankensteinAudioProcessor::finishBlock(juce::AudioBuffer<float>& buffer, int sampleCount, float master)
{
    std::array<bool, channelCount> ownOutput {};

    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto index = static_cast<size_t>(channel);
        syncTrackFx(channel);
        fxUnits[index].setLineLength(fxFramesPerLine);

        float* left = trackBuffers[index * 2].data();
        float* right = trackBuffers[index * 2 + 1].data();

        if (fxUnits[index].isActive())
        {
            fxUnits[index].process(left, right, sampleCount);
            for (int band = 0; band < fx::kCompBands; ++band)
                gainReduction[index][static_cast<size_t>(band)].store(fxUnits[index].gainReductionDb(band), std::memory_order_relaxed);
        }
        else
        {
            for (auto& meter : gainReduction[index])
                meter.store(0.0f, std::memory_order_relaxed);
        }

        // The scope shows the track as it leaves its effects.
        auto head = scopeHead[index];
        for (int i = 0; i < sampleCount; ++i)
        {
            scopeRing[index][static_cast<size_t>(head)] = 0.5f * (left[i] + right[i]);
            head = (head + 1) & (scopeSize - 1);
        }
        scopeHead[index] = head;
        scopePublished[index].store(head, std::memory_order_release);

        // The track's own output: its audio after volume, mute, solo and effects (not the master
        // level or the soft clip). Only if the host has switched that output on.
        if (auto* bus = getBus(false, 1 + channel); bus != nullptr && bus->isEnabled() && bus->getNumberOfChannels() > 0)
        {
            auto trackOutput = getBusBuffer(buffer, false, 1 + channel);
            trackOutput.copyFrom(0, 0, left, sampleCount);
            if (trackOutput.getNumChannels() > 1)
                trackOutput.copyFrom(1, 0, right, sampleCount);

            // A test tone from the editor goes to this output only (never the main mix), so the
            // routing in the DAW can be checked without playing the pattern.
            if (outputTestRequested[index].exchange(false))
                testToneLeft[index] = juce::roundToInt(preparedSampleRate * 1.0);

            if (testToneLeft[index] > 0)
            {
                const auto length = juce::jmin(sampleCount, testToneLeft[index]);
                const auto step = 6.283185307179586 * 440.0 / preparedSampleRate;
                for (int i = 0; i < length; ++i)
                {
                    const auto tone = static_cast<float>(0.25 * std::sin(testTonePhase[index]));
                    testTonePhase[index] += step;
                    for (int c = 0; c < trackOutput.getNumChannels(); ++c)
                        trackOutput.addSample(c, i, tone);
                }
                testToneLeft[index] -= length;
                if (testToneLeft[index] <= 0)
                    testTonePhase[index] = 0.0;
            }

            // "Own output only" takes the track out of the main mix, so the host does not
            // hear it twice when both are routed.
            ownOutput[index] = parameterPointers.direct[index]->load() > 0.5f;
        }
    }

    auto mainOutput = getBusBuffer(buffer, false, 0);
    if (mainOutput.getNumChannels() > 0)
    {
        float* outLeft = mainOutput.getWritePointer(0);
        float* outRight = mainOutput.getNumChannels() > 1 ? mainOutput.getWritePointer(1) : nullptr;
        for (int i = 0; i < sampleCount; ++i)
        {
            float mixedLeft = 0.0f;
            float mixedRight = 0.0f;
            for (size_t channel = 0; channel < channelCount; ++channel)
            {
                if (ownOutput[channel])
                    continue;
                mixedLeft += trackBuffers[channel * 2][static_cast<size_t>(i)];
                mixedRight += trackBuffers[channel * 2 + 1][static_cast<size_t>(i)];
            }
            outLeft[i] = ft::fastTanh(mixedLeft * master);
            if (outRight != nullptr)
                outRight[i] = ft::fastTanh(mixedRight * master);
        }
    }
}

void FrankensteinAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
    juce::MidiBuffer generatedMidi;

    const auto hostSync = parameterPointers.hostSync->load() > 0.5f;
    const auto isRunning = parameterPointers.run->load() > 0.5f;
    const auto master = parameterPointers.master->load();
    const auto tempoParameter = parameterPointers.tempo->load();
    const auto patternNow = getCurrentPattern();
    const auto lengthNow = getPatternLength();

    std::array<float, channelCount> trackGains {};
    for (int channel = 0; channel < channelCount; ++channel)
    {
        trackGains[static_cast<size_t>(channel)] = isTrackAudible(channel)
            ? parameterPointers.volume[static_cast<size_t>(channel)]->load()
            : 0.0f;
    }

    if (patternNow != lastPattern || lengthNow != lastPatternLength)
    {
        lastAbsoluteLine = -1;
        lastPattern = patternNow;
        lastPatternLength = lengthNow;
    }

    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto index = static_cast<size_t>(channel);

        if (engineResetRequested[index].exchange(false))
            engines[index].reset();
    }

    auto bpm = static_cast<double>(tempoParameter);
    auto ppqStart = internalPpq;
    auto running = isRunning;
    if (hostSync)
    {
        running = false;
        if (auto* transport = getPlayHead())
        {
            if (const auto position = transport->getPosition())
            {
                running = position->getIsPlaying();
                bpm = position->getBpm().orFallback(bpm);
                ppqStart = position->getPpqPosition().orFallback(0.0);
            }
        }
    }

    lastBpm.store(bpm, std::memory_order_relaxed);

    if (!running || bpm <= 0.0)
    {
        stopVoices(generatedMidi);

        // Nothing is playing, but an echo or reverb may still be ringing out. The effects keep
        // running on silence until the tails have faded, which also lets the scope settle.
        const auto stoppedFrames = buffer.getNumSamples();
        if (stoppedFrames <= maxBlockFrames)
        {
            for (auto& block : trackBuffers)
                std::fill(block.begin(), block.begin() + stoppedFrames, 0.0f);
            finishBlock(buffer, stoppedFrames, master);
        }

        midiMessages.swapWith(generatedMidi);
        return;
    }

    const auto sampleCount = buffer.getNumSamples();
    if (sampleCount > maxBlockFrames)      // far larger than any host sends; stay silent rather than overrun
    {
        midiMessages.swapWith(generatedMidi);
        return;
    }
    const auto secondsPerQuarter = 60.0 / bpm;

    const auto samplesPerQuarter = juce::jmax(1.0, preparedSampleRate * secondsPerQuarter);
    const auto ppqAtEnd = ppqStart + static_cast<double>(sampleCount) / samplesPerQuarter;
    const auto lastLineInBlock = lineForPpq(ppqAtEnd);

    auto nextLine = lineForPpq(ppqStart);
    if (nextLine <= lastAbsoluteLine)
        nextLine = lastAbsoluteLine + 1;

    const auto framesPerLine = samplesPerQuarter / linesPerQuarter;
    const auto framesPerTick = framesPerLine / static_cast<double>(ft::kTicksPerLine);

    // A time-synced sample reads this every sample, so a tempo change reaches it at once.
    for (auto& engine : engines)
        engine.setTiming(framesPerLine);
    fxFramesPerLine = framesPerLine;

    int sampleIndex = 0;
    while (sampleIndex < sampleCount)
    {
        auto nextBoundary = sampleCount;
        if (nextLine <= lastLineInBlock)
        {
            const auto linePpq = ppqForLine(nextLine);
            const auto offset = static_cast<int>(std::llround((linePpq - ppqStart) * samplesPerQuarter));
            nextBoundary = juce::jlimit(sampleIndex, sampleCount, offset);
        }

        for (; sampleIndex < nextBoundary; ++sampleIndex)
        {
            //  Ticks fire at their exact sample, so arpeggio, slides, retrigger,
            //  delay and cut are all measured against the line, not the block.
            if (lineActive && tickIndex + 1 < ft::kTicksPerLine
                && lineClock >= static_cast<double>(tickIndex + 1) * framesPerTick)
            {
                ++tickIndex;
                for (auto& engine : engines)
                    engine.tick(tickIndex);
            }

            // Each track's block is collected first; its EQ and compressor run on the whole
            // block afterwards, and then the tracks are mixed.
            for (int channel = 0; channel < channelCount; ++channel)
            {
                const auto index = static_cast<size_t>(channel);
                float trackLeft = 0.0f;
                float trackRight = 0.0f;
                engines[index].render(trackGains[index], trackLeft, trackRight);
                trackBuffers[index * 2][static_cast<size_t>(sampleIndex)] = trackLeft;
                trackBuffers[index * 2 + 1][static_cast<size_t>(sampleIndex)] = trackRight;
            }

            lineClock += 1.0;
        }

        if (nextBoundary < sampleCount)
        {
            beginLine(nextLine, sampleIndex, sampleCount, generatedMidi, framesPerLine);
            lastAbsoluteLine = nextLine;
            ++nextLine;
        }
    }

    finishBlock(buffer, sampleCount, master);

    //  Publish what each track is playing for the waveform highlight.
    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto& voice = engines[static_cast<size_t>(channel)].current();
        if (voice.active && voice.started)
        {
            int slice = 0;
            float within = 0.0f;
            voice.readout(slice, within);
            playingSlices[static_cast<size_t>(channel)].store(slice, std::memory_order_relaxed);
            playingPositions[static_cast<size_t>(channel)].store(within, std::memory_order_relaxed);
        }
    }

    if (!hostSync)
        internalPpq = ppqAtEnd;

    midiMessages.swapWith(generatedMidi);
}

void FrankensteinAudioProcessor::getStateInformation(juce::MemoryBlock& destinationData)
{
    auto state = parameters.copyState();

    // replaceState() leaves the restored TrackerData inside the live tree, so
    // copyState() carries the OLD one back out. Drop any before adding the
    // fresh one, or every save after the first reload writes stale data first.
    for (auto old = state.getChildWithName("TrackerData"); old.isValid();
         old = state.getChildWithName("TrackerData"))
        state.removeChild(old, nullptr);

    // The same stale-child problem as above applies to the effects.
    for (auto old = state.getChildWithName("TrackFx"); old.isValid(); old = state.getChildWithName("TrackFx"))
        state.removeChild(old, nullptr);

    juce::ValueTree effects("TrackFx");
    for (int channel = 0; channel < channelCount; ++channel)
        effects.setProperty("t" + juce::String(channel), juce::String(fx::toString(getTrackFx(channel))), nullptr);
    state.addChild(effects, -1, nullptr);

    juce::ValueTree tracker("TrackerData");

    // Only cells that actually hold something are written, each with its own
    // pattern/track/line. Writing all 16,384 cells as text took long enough
    // that Bitwig gave up waiting for the state, which is what its "did not
    // save its state within a reasonable time" message meant. An empty project
    // now writes nothing at all.
    juce::String encoded;
    int written = 0;
    {
        const juce::SpinLock::ScopedLockType lock(patternLock);
        for (int pattern = 0; pattern < patternCount; ++pattern)
        {
            for (int track = 0; track < channelCount; ++track)
            {
                for (int line = 0; line < lineCount; ++line)
                {
                    const auto& cell = patternBank[static_cast<size_t>(pattern)]
                                                  [static_cast<size_t>(track)]
                                                  [static_cast<size_t>(line)];

                    if (cell.note < 0 && cell.command.command == CmdNone)
                        continue;

                    encoded << pattern << ':' << track << ':' << line
                            << ':' << cell.note << ':' << cell.velocity << ':' << cell.slice
                            << ':' << cell.command.command
                            << ':' << cell.command.valueX
                            << ':' << cell.command.valueY
                            << ':' << cell.command.extra1
                            << ':' << cell.command.extra2
                            << ':' << cell.command.extra3
                            << ':' << cell.command.extra4;
                    encoded << ',';
                    ++written;
                }
            }
        }
    }
    tracker.setProperty("cells", encoded, nullptr);
    tracker.setProperty("cellCount", written, nullptr);

    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto settings = getSampleSettings(channel);
        juce::ValueTree track("Track");
        track.setProperty("index", channel, nullptr);
        const auto savedPath = getSamplePath(channel);
        track.setProperty("path", savedPath, nullptr);
        track.setProperty("startFrame", settings.startFrame, nullptr);
        track.setProperty("endFrame", settings.endFrame, nullptr);
        track.setProperty("gain", settings.gain, nullptr);
        track.setProperty("fadeIn", settings.fadeInFrames, nullptr);
        track.setProperty("fadeOut", settings.fadeOutFrames, nullptr);
        track.setProperty("reverse", settings.reverse, nullptr);
        track.setProperty("normalize", settings.normalize, nullptr);
        track.setProperty("loopSlices", settings.loopSlices, nullptr);
        track.setProperty("tuneSemitones", settings.tuneSemitones, nullptr);
        track.setProperty("tuneCents", settings.tuneCents, nullptr);
        track.setProperty("timeMode", settings.timeMode, nullptr);
        track.setProperty("fitLines", settings.fitLines, nullptr);
        track.setProperty("sampleBpm", settings.sampleBpm, nullptr);
        track.setProperty("sliceCount", settings.slicePointCount, nullptr);

        juce::String slicePoints;
        for (int i = 0; i < settings.slicePointCount; ++i)
            slicePoints << juce::String(settings.slicePoints[static_cast<size_t>(i)], 6) << ',';
        track.setProperty("slicePoints", slicePoints, nullptr);

        tracker.addChild(track, -1, nullptr);
    }

    state.addChild(tracker, -1, nullptr);

    juce::MemoryOutputStream stream(destinationData, false);
    state.writeToStream(stream);
}

void FrankensteinAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    auto state = juce::ValueTree::readFromData(data, static_cast<size_t>(sizeInBytes));
    if (!state.isValid())
        return;

    // The parameter tree is found wherever it sits rather than only at the
    // root. Hosts re-wrap the root on some save paths, and requiring the exact
    // type there lost the pattern, length, tempo and track levels silently
    // while the cells below still loaded.
    auto parameterState = state.hasType("FRANKENSTEIN") ? state
                                                        : state.getChildWithName("FRANKENSTEIN");
    auto tracker = state.getChildWithName("TrackerData");
    if (!tracker.isValid() && parameterState.isValid())
        tracker = parameterState.getChildWithName("TrackerData");
    auto effects = state.getChildWithName("TrackFx");
    if (!effects.isValid() && parameterState.isValid())
        effects = parameterState.getChildWithName("TrackFx");

    if (parameterState.isValid())
    {
        // Hand the parameters over without the tracker data, so it does not
        // stay inside the live tree and get written back out stale.
        auto parametersOnly = parameterState.createCopy();
        for (auto old = parametersOnly.getChildWithName("TrackerData"); old.isValid();
             old = parametersOnly.getChildWithName("TrackerData"))
            parametersOnly.removeChild(old, nullptr);
        for (auto old = parametersOnly.getChildWithName("TrackFx"); old.isValid();
             old = parametersOnly.getChildWithName("TrackFx"))
            parametersOnly.removeChild(old, nullptr);
        parameters.replaceState(parametersOnly);
    }

    // Each track's EQ and compressor. A project saved before they existed has none, which
    // means every track starts flat and off.
    for (int channel = 0; channel < channelCount; ++channel)
    {
        fx::TrackFxSettings loaded;
        if (effects.isValid())
            fx::fromString(effects.getProperty("t" + juce::String(channel)).toString().toStdString(), loaded);
        setTrackFx(channel, loaded);
    }

    if (!tracker.isValid())
        return;

    // The cells are loaded only when the incoming state actually has some. An
    // empty string means the host saved from an instance with no pattern in it,
    // and clearing the bank then would throw away what is loaded and put
    // nothing back. This guard covers the cells ONLY - the track settings below
    // must always be restored, which is why this is a nested block and not an
    // early return from the function.
    const auto encoded = tracker.getProperty("cells").toString();
    if (encoded.isNotEmpty())
    {
        const juce::SpinLock::ScopedLockType lock(patternLock);
        for (auto& pattern : patternBank)
            for (auto& track : pattern)
                for (auto& cell : track)
                    cell = {};

        auto tokens = juce::StringArray::fromTokens(encoded, ",", "");
        for (const auto& token : tokens)
        {
            if (token.isEmpty())
                continue;

            auto fields = juce::StringArray::fromTokens(token, ":", "");
            if (fields.size() < 9)
                continue;

            const auto pattern = fields[0].getIntValue();
            const auto track = fields[1].getIntValue();
            const auto line = fields[2].getIntValue();
            if (pattern < 0 || pattern >= patternCount || track < 0 || track >= channelCount || line < 0 || line >= lineCount)
                continue;

            Cell cell;
            cell.note = fields[3].getIntValue();
            cell.velocity = fields[4].getIntValue();
            cell.slice = fields[5].getIntValue();
            cell.command.command = juce::jlimit(0, numCommands - 1, fields[6].getIntValue());
            cell.command.valueX = fields[7].getIntValue();
            cell.command.valueY = fields[8].getIntValue();
            if (fields.size() >= 13)
            {
                cell.command.extra1 = juce::jlimit(-127, 127, fields[9].getIntValue());
                cell.command.extra2 = juce::jlimit(-127, 127, fields[10].getIntValue());
                cell.command.extra3 = juce::jlimit(-127, 127, fields[11].getIntValue());
                cell.command.extra4 = juce::jlimit(-127, 127, fields[12].getIntValue());
            }
            patternBank[static_cast<size_t>(pattern)][static_cast<size_t>(track)][static_cast<size_t>(line)] = cell;
        }
    }

    for (int index = 0; index < tracker.getNumChildren(); ++index)
    {
        const auto track = tracker.getChild(index);
        if (!track.hasType("Track"))
            continue;

        // The channel is taken from the property when it is a sane integer,
        // and otherwise from the node's position. Hosts do not always hand the
        // property back as an int, and requiring it here silently dropped the
        // whole track - which is why the sample and its settings came back
        // empty while the notes, stored as one string, survived.
        auto channel = index;
        if (const auto storedIndex = track.getProperty("index");
            storedIndex.isInt() || storedIndex.isDouble())
        {
            const auto asInt = static_cast<int>(storedIndex);
            if (asInt >= 0 && asInt < channelCount)
                channel = asInt;
        }
        if (channel < 0 || channel >= channelCount)
            continue;

        SampleSettings settings;
        settings.startFrame = static_cast<int>(track.getProperty("startFrame"));
        settings.endFrame = static_cast<int>(track.getProperty("endFrame"));
        settings.gain = static_cast<float>(track.getProperty("gain"));
        settings.fadeInFrames = static_cast<float>(track.getProperty("fadeIn"));
        settings.fadeOutFrames = static_cast<float>(track.getProperty("fadeOut"));
        settings.reverse = static_cast<bool>(track.getProperty("reverse"));
        settings.normalize = static_cast<bool>(track.getProperty("normalize"));
        settings.loopSlices = static_cast<bool>(track.getProperty("loopSlices"));
        settings.tuneSemitones = static_cast<int>(track.getProperty("tuneSemitones"));
        settings.tuneCents = static_cast<int>(track.getProperty("tuneCents"));
        settings.timeMode = static_cast<int>(track.getProperty("timeMode"));      // missing in old projects: 0
        settings.fitLines = static_cast<int>(track.getProperty("fitLines"));
        settings.sampleBpm = static_cast<float>(static_cast<double>(track.getProperty("sampleBpm")));

        settings.slicePointCount = juce::jlimit(2, maxSlices + 1, static_cast<int>(track.getProperty("sliceCount")));

        const auto encodedPoints = track.getProperty("slicePoints").toString();
        auto points = juce::StringArray::fromTokens(encodedPoints, ",", "");
        for (int i = 0; i < settings.slicePointCount && i < points.size(); ++i)
            settings.slicePoints[static_cast<size_t>(i)] = points[i].getFloatValue();
        settings.slicePoints[0] = 0.0f;
        settings.slicePoints[static_cast<size_t>(settings.slicePointCount - 1)] = 1.0f;

        const auto path = track.getProperty("path").toString();
        if (path.isNotEmpty())
        {
            expectedSampleNames[static_cast<size_t>(channel)] = path;
            samplePaths[static_cast<size_t>(channel)] = path;
        }

        // The saved settings go in first, whatever happens to the audio file.
        // They describe the sample that was in the project, so they must
        // survive even when the file behind them cannot be found - otherwise
        // LOOP SLICE, the trim, the gain and the tune are all lost on a reopen
        // and there is nothing to restore them from.
        setSampleSettings(channel, settings);

        // The audio itself is a best-effort upgrade on top of those settings.
        // loadSample(..., false) leaves the settings alone, so a project whose
        // file has moved keeps its setup and simply reports the audio missing.
        if (path.isNotEmpty())
        {
            const juce::File file(path);
            if (file.existsAsFile())
            {
                juce::String error;
                loadSample(channel, file, error, false);
            }
            else
            {
                sampleMissing[static_cast<size_t>(channel)].store(true, std::memory_order_relaxed);
            }
        }
    }

    // The state is in. Tell the editor, which re-reads every control through
    // one path. This is what makes the UI agree with the project: before, the
    // editor read its values at construction, before the host had restored
    // anything, and never looked again.
    if (onStateRestored)
        onStateRestored();
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new FrankensteinAudioProcessor();
}

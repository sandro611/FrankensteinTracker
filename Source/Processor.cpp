#include "Processor.h"
#include "Editor.h"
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

FrankensteinAudioProcessor::FrankensteinAudioProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      parameters(*this, nullptr, "FRANKENSTEIN", createParameterLayout())
{
    activeMidiNotes.fill(-1);
    voiceCursors.fill(0);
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
    }

    return { layout.begin(), layout.end() };
}

juce::String FrankensteinAudioProcessor::commandName(int command)
{
    switch (command)
    {
        case CmdPitchSlide: return "Pitch Slide";
        case CmdVibrato:    return "Vibrato";
        case CmdArpeggio:   return "Arpeggio";
        case CmdRoll:       return "Note Roll";
        case CmdDelay:      return "Note Delay";
        case CmdCut:        return "Note Cut";
        default:            return "---";
    }
}

char FrankensteinAudioProcessor::commandLetter(int command)
{
    switch (command)
    {
        case CmdPitchSlide: return 'B';
        case CmdVibrato:    return '4';
        case CmdArpeggio:   return '0';
        case CmdRoll:       return 'E';
        case CmdDelay:      return 'D';
        case CmdCut:        return 'C';
        default:            return '-';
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

    for (auto& trackVoices : voices)
        for (auto& voice : trackVoices)
            voice.active = false;

    activeMidiNotes.fill(-1);
    voiceCursors.fill(0);
}

void FrankensteinAudioProcessor::releaseResources()
{
    for (auto& trackVoices : voices)
        for (auto& voice : trackVoices)
            voice.active = false;

    activeMidiNotes.fill(-1);
}

bool FrankensteinAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto output = layouts.getMainOutputChannelSet();
    return output == juce::AudioChannelSet::mono() || output == juce::AudioChannelSet::stereo();
}

int FrankensteinAudioProcessor::getCurrentPattern() const
{
    return juce::jlimit(0, patternCount - 1, juce::roundToInt(parameters.getRawParameterValue("pattern")->load()));
}

int FrankensteinAudioProcessor::getPatternLength() const
{
    static constexpr int lengths[] { 16, 32, 64, 128 };
    const auto choice = juce::jlimit(0, 3, juce::roundToInt(parameters.getRawParameterValue("length")->load()));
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
                              + "," + juce::String(cell.command.valueX) + "," + juce::String(cell.command.valueY));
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
            cell.command.command = f[6].getIntValue();
            cell.command.valueX = f[7].getIntValue();
            cell.command.valueY = f[8].getIntValue();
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

void FrankensteinAudioProcessor::applyCommand(Voice& voice, const CommandCell& command)
{
    //  Reset every effect field, so a command on one line cannot leak into the
    //  next note on the track.
    voice.startTick = 0;
    voice.cutTick = -1;
    voice.glideTarget = 0.0;
    voice.glideSpeed = 0.0;
    voice.vibratoSpeed = 0;
    voice.vibratoDepth = 0;
    voice.arpX = 0;
    voice.arpY = 0;
    voice.arpPhase = 0;
    voice.rollRate = 0;
    voice.rollRows = 0;
    voice.rollCount = 0;
    voice.basePlaybackRate = voice.playbackRate;

    switch (command.command)
    {
        case CmdPitchSlide:
            //  Bxx: slide to the next note on this track. The speed is the step
            //  per sample, scaled so a low value glides and a high one swoops.
            voice.glideSpeed = static_cast<double>(juce::jmax(1, command.valueX)) * 0.00002;
            break;

        case CmdVibrato:
            //  4xy: speed and depth. Depth 0 means off.
            voice.vibratoSpeed = juce::jlimit(0, 15, command.valueX);
            voice.vibratoDepth = juce::jlimit(0, 15, command.valueY);
            break;

        case CmdArpeggio:
            //  0xy: cycle root, +x, +y semitones while the note sounds.
            voice.arpX = juce::jlimit(0, 15, command.valueX);
            voice.arpY = juce::jlimit(0, 15, command.valueY);
            break;

        case CmdRoll:
            //  Exy: x repeats per row, for y rows.
            voice.rollRate = juce::jlimit(0, 15, command.valueX);
            voice.rollRows = juce::jlimit(0, 15, command.valueY);
            voice.rollCount = voice.rollRate * voice.rollRows;
            voice.rollStartFrame = voice.startSample;
            break;

        case CmdDelay:
            //  Dxx: hold the note silent for x ticks of this line.
            voice.startTick = juce::jlimit(0, ticksPerLine - 1, command.valueX);
            voice.cutTick = -1;
            break;

        case CmdCut:
            //  Cxx: stop the note x ticks into this line.
            voice.cutTick = juce::jlimit(0, ticksPerLine - 1, command.valueX);
            voice.startTick = 0;
            break;

        default:
            break;
    }
}

void FrankensteinAudioProcessor::beginLine(int absoluteLine, int sampleOffset,
                                           juce::MidiBuffer& outputMidi, int framesUntilNextLine)
{
    const auto patternIndex = getCurrentPattern();
    const auto length = getPatternLength();
    const auto line = ((absoluteLine % length) + length) % length;

    //  How many samples one tick of this line lasts. Delay and cut are measured
    //  in ticks, so this is what turns them into a timeline.
    const auto framesPerTick = juce::jmax(1, framesUntilNextLine / ticksPerLine);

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
        const auto muted = parameters.getRawParameterValue(parameterId("mute", channel))->load() > 0.5f;

        if (activeMidiNotes[trackIndex] >= 0)
        {
            outputMidi.addEvent(juce::MidiMessage::noteOff(channel + 1, activeMidiNotes[trackIndex]), sampleOffset);
            activeMidiNotes[trackIndex] = -1;
        }

        if (cell.note < 0 || muted)
            continue;

        //  The MIDI note fires at the delayed tick, so what you hear and what
        //  the host records agree with the audio.
        const auto delayTicks = cell.command.command == CmdDelay
                                    ? juce::jlimit(0, ticksPerLine - 1, cell.command.valueX)
                                    : 0;
        const auto midiOffset = juce::jlimit(0, juce::jmax(0, framesUntilNextLine - 1),
                                             sampleOffset + delayTicks * framesPerTick);

        outputMidi.addEvent(juce::MidiMessage::noteOn(channel + 1, cell.note,
                                                      static_cast<juce::uint8>(cell.velocity)), midiOffset);
        activeMidiNotes[trackIndex] = cell.note;

        auto* sample = currentSamples[trackIndex].load(std::memory_order_acquire);
        if (sample == nullptr || sample->audio.getNumSamples() <= 0)
            continue;

        auto settings = getSampleSettings(channel);
        const auto totalFrames = sample->audio.getNumSamples();
        const auto sliceCount = juce::jmax(1, settings.slicePointCount - 1);
        const auto slice = juce::jlimit(0, sliceCount - 1, cell.slice);

        const auto regionStart = juce::jlimit(0, totalFrames - 1, settings.startFrame);
        const auto regionEnd = juce::jlimit(regionStart + 1, totalFrames,
                                            settings.endFrame > 0 ? settings.endFrame : totalFrames);
        const auto regionLength = static_cast<float>(regionEnd - regionStart);

        const auto sliceStartFraction = settings.slicePoints[static_cast<size_t>(slice)];
        const auto sliceEndFraction = settings.slicePoints[static_cast<size_t>(slice + 1)];
        auto start = regionStart + juce::roundToInt(sliceStartFraction * regionLength);
        auto end = regionStart + juce::roundToInt(sliceEndFraction * regionLength);
        start = juce::jlimit(regionStart, regionEnd - 1, start);
        end = juce::jlimit(start + 1, regionEnd, end);
        if (end <= start)
            continue;

        const auto voiceIndex = static_cast<size_t>(voiceCursors[trackIndex]++ % voicesPerTrack);
        auto& voice = voices[trackIndex][voiceIndex];
        voice.active = true;
        voice.sample = sample;
        voice.startSample = start;
        voice.endSample = end;

        voice.settingsStart = regionStart;
        voice.settingsEnd = regionEnd;
        voice.settingsGain = settings.gain;
        voice.settingsFadeIn = settings.fadeInFrames;
        voice.settingsFadeOut = settings.fadeOutFrames;
        voice.settingsLoop = settings.loopSlices;
        voice.settingsSlicePoints = settings.slicePoints;
        voice.settingsSlicePointCount = settings.slicePointCount;
        voice.publishReadout = false;

        const auto semitoneOffset = static_cast<double>(cell.note - 60 + settings.tuneSemitones)
                                  + static_cast<double>(settings.tuneCents) / 100.0;
        const auto semitoneRatio = std::pow(2.0, semitoneOffset / 12.0);
        voice.playbackRate = juce::jlimit(0.03125, 16.0, sample->sampleRate / preparedSampleRate * semitoneRatio);

        voice.velocity = static_cast<float>(cell.velocity) / 127.0f;
        voice.position = settings.reverse ? static_cast<double>(end - 1)
                                          : static_cast<double>(start);
        voice.sourceFinished = false;

        //  The clock the effects read. Reset here so each line starts at zero.
        voice.tick = 0;
        voice.framesPerTick = framesPerTick;

        //  Pitch slide targets the next note on this track, if there is one.
        if (cell.command.command == CmdPitchSlide)
        {
            const auto nextNote = [&]
            {
                for (int look = 1; look <= length; ++look)
                {
                    const auto probe = ((line + look) % length);
                    const auto probeCell = getCell(patternIndex, channel, probe);
                    if (probeCell.note >= 0)
                        return probeCell.note;
                }
                return -1;
            }();

            if (nextNote >= 0)
            {
                const auto targetOffset = static_cast<double>(nextNote - 60 + settings.tuneSemitones)
                                        + static_cast<double>(settings.tuneCents) / 100.0;
                voice.glideTarget = juce::jlimit(0.03125, 16.0,
                                                 sample->sampleRate / preparedSampleRate
                                                     * std::pow(2.0, targetOffset / 12.0));
            }
        }

        applyCommand(voice, cell.command);
    }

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
        for (auto& voice : voices[index])
            voice.active = false;
    }
    lastAbsoluteLine = -1;
    playingLine.store(-1, std::memory_order_relaxed);
}

void FrankensteinAudioProcessor::renderVoice(Voice& voice, float trackGain, float& left, float& right)
{
    if (!voice.active || voice.sample == nullptr)
        return;

    const auto& audio = voice.sample->audio;

    //  Advance the line clock first. Everything timed inside the row hangs off
    //  this, so delay and cut are simply comparisons against it.
    ++voice.tick;

    const auto startTick = voice.startTick;
    const auto cutTick = voice.cutTick;

    //  A note held back by a delay is silent but still counts down.
    if (voice.tick <= startTick)
        return;

    if (cutTick >= 0 && voice.tick >= cutTick)
    {
        voice.sourceFinished = true;
        voice.active = false;
        return;
    }

    auto inputLeft = 0.0f;
    auto inputRight = 0.0f;

    if (!voice.sourceFinished && voice.position >= static_cast<double>(voice.startSample)
        && voice.position < static_cast<double>(voice.endSample))
    {
        const auto index = juce::jlimit(voice.startSample, voice.endSample - 1,
                                        static_cast<int>(voice.position));
        const auto nextIndex = juce::jmin(index + 1, voice.endSample - 1);
        const auto frameFraction = static_cast<float>(voice.position - static_cast<double>(index));

        //  Trim fades.
        auto fade = 1.0f;
        const auto framesFromStart = static_cast<float>(index - voice.settingsStart);
        const auto framesToEnd = static_cast<float>(voice.settingsEnd - index);
        if (voice.settingsFadeIn > 0.0f && framesFromStart < voice.settingsFadeIn)
            fade *= juce::jlimit(0.0f, 1.0f, framesFromStart / voice.settingsFadeIn);
        if (voice.settingsFadeOut > 0.0f && framesToEnd < voice.settingsFadeOut)
            fade *= juce::jlimit(0.0f, 1.0f, framesToEnd / voice.settingsFadeOut);

        const auto gain = voice.velocity * trackGain * voice.settingsGain * fade;
        inputLeft = juce::jmap(frameFraction, audio.getSample(0, index), audio.getSample(0, nextIndex)) * gain;
        inputRight = juce::jmap(frameFraction, audio.getSample(1, index), audio.getSample(1, nextIndex)) * gain;

        //  Pitch slide: walk towards the target rate.
        if (voice.glideSpeed > 0.0 && voice.glideTarget > 0.0)
        {
            if (voice.playbackRate < voice.glideTarget)
                voice.playbackRate = juce::jmin(voice.glideTarget, voice.playbackRate + voice.glideSpeed);
            else if (voice.playbackRate > voice.glideTarget)
                voice.playbackRate = juce::jmax(voice.glideTarget, voice.playbackRate - voice.glideSpeed);
        }

        auto advanceRate = voice.playbackRate;

        //  Vibrato: pitch modulation folded into the read rate.
        if (voice.vibratoSpeed > 0 && voice.vibratoDepth > 0)
        {
            const auto rate = static_cast<double>(voice.vibratoSpeed) * 2.0;
            const auto depth = static_cast<double>(voice.vibratoDepth) / 15.0 * 0.06;
            advanceRate *= 1.0 + depth * std::sin(voice.modulationPhase * rate);
        }

        //  Arpeggio: step through root, +x, +y while the note sounds.
        if (voice.arpX > 0 || voice.arpY > 0)
        {
            const auto phase = voice.arpPhase % 3;
            const auto semitones = phase == 0 ? 0 : (phase == 1 ? voice.arpX : voice.arpY);
            advanceRate = voice.basePlaybackRate * std::pow(2.0, static_cast<double>(semitones) / 12.0);
            ++voice.arpPhase;
        }

        voice.modulationPhase += 1.0 / juce::jmax(1.0, preparedSampleRate);

        voice.position += advanceRate;

        //  Publish the playback readout for the waveform highlight.
        if (voice.settingsSlicePointCount > 1)
        {
            const auto regionLength = static_cast<float>(juce::jmax(1, voice.settingsEnd - voice.settingsStart));
            const auto regionFraction = juce::jlimit(0.0f, 1.0f,
                static_cast<float>(voice.position - static_cast<double>(voice.settingsStart)) / regionLength);

            auto playingSlice = 0;
            for (int i = 1; i < voice.settingsSlicePointCount; ++i)
                if (regionFraction >= voice.settingsSlicePoints[static_cast<size_t>(i - 1)])
                    playingSlice = i - 1;
            playingSlice = juce::jlimit(0, voice.settingsSlicePointCount - 2, playingSlice);

            const auto sliceStartPoint = voice.settingsSlicePoints[static_cast<size_t>(playingSlice)];
            const auto sliceEndPoint = voice.settingsSlicePoints[static_cast<size_t>(playingSlice + 1)];
            const auto within = sliceEndPoint > sliceStartPoint
                ? juce::jlimit(0.0f, 1.0f, (regionFraction - sliceStartPoint) / (sliceEndPoint - sliceStartPoint))
                : 0.0f;

            voice.playingSliceOut = playingSlice;
            voice.playingPositionOut = within;
            voice.publishReadout = true;
        }

        if (voice.position < static_cast<double>(voice.startSample)
            || voice.position >= static_cast<double>(voice.endSample))
        {
            //  Roll: restart the note while repeats remain, then fall back to
            //  looping the slice or stopping.
            if (voice.rollRate > 0 && voice.rollCount > 0)
            {
                --voice.rollCount;
                voice.position = static_cast<double>(voice.rollStartFrame);
            }
            else if (voice.settingsLoop)
            {
                voice.position = static_cast<double>(voice.startSample);
            }
            else
            {
                voice.sourceFinished = true;
            }
        }
    }
    else
    {
        voice.sourceFinished = true;
    }

    if (voice.sourceFinished && !voice.settingsLoop && voice.rollCount <= 0)
        voice.active = false;

    left += inputLeft;
    right += inputRight;
}

void FrankensteinAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
    juce::MidiBuffer generatedMidi;

    const auto hostSync = parameters.getRawParameterValue("hostSync")->load() > 0.5f;
    const auto isRunning = parameters.getRawParameterValue("run")->load() > 0.5f;
    const auto master = parameters.getRawParameterValue("master")->load();
    const auto tempoParameter = parameters.getRawParameterValue("tempo")->load();
    const auto patternNow = getCurrentPattern();
    const auto lengthNow = getPatternLength();

    std::array<float, channelCount> trackGains {};
    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto muted = parameters.getRawParameterValue(parameterId("mute", channel))->load() > 0.5f;
        trackGains[static_cast<size_t>(channel)] = muted ? 0.0f : parameters.getRawParameterValue(parameterId("volume", channel))->load();
    }

    if (patternNow != lastPattern || lengthNow != lastPatternLength)
    {
        lastAbsoluteLine = -1;
        lastPattern = patternNow;
        lastPatternLength = lengthNow;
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

    if (!running || bpm <= 0.0)
    {
        stopVoices(generatedMidi);
        midiMessages.swapWith(generatedMidi);
        return;
    }

    const auto sampleCount = buffer.getNumSamples();
    const auto outputChannels = buffer.getNumChannels();
    const auto secondsPerQuarter = 60.0 / bpm;

    const auto samplesPerQuarter = juce::jmax(1.0, preparedSampleRate * secondsPerQuarter);
    const auto ppqAtEnd = ppqStart + static_cast<double>(sampleCount) / samplesPerQuarter;
    const auto lastLineInBlock = lineForPpq(ppqAtEnd);

    auto nextLine = lineForPpq(ppqStart);
    if (nextLine <= lastAbsoluteLine)
        nextLine = lastAbsoluteLine + 1;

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
            float mixedLeft = 0.0f;
            float mixedRight = 0.0f;
            for (int channel = 0; channel < channelCount; ++channel)
                for (auto& voice : voices[static_cast<size_t>(channel)])
                {
                    renderVoice(voice, trackGains[static_cast<size_t>(channel)], mixedLeft, mixedRight);

                    // The voice published what it is sounding; lift it into the
                    // per-track readout the waveform view reads.
                    if (voice.publishReadout)
                    {
                        const auto trackIndex = static_cast<size_t>(channel);
                        playingSlices[trackIndex].store(voice.playingSliceOut, std::memory_order_relaxed);
                        playingPositions[trackIndex].store(voice.playingPositionOut, std::memory_order_relaxed);
                        voice.publishReadout = false;
                    }
                }

            const auto outputLeft = std::tanh(mixedLeft * master);
            const auto outputRight = std::tanh(mixedRight * master);
            if (outputChannels > 0)
                buffer.setSample(0, sampleIndex, outputLeft);
            if (outputChannels > 1)
                buffer.setSample(1, sampleIndex, outputRight);
        }

        if (nextBoundary < sampleCount)
        {
            beginLine(nextLine, sampleIndex, generatedMidi, nextBoundary - sampleIndex > 0 ? nextBoundary - sampleIndex : sampleCount - sampleIndex);
            lastAbsoluteLine = nextLine;
            ++nextLine;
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
                            << ':' << cell.command.valueY;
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

    if (parameterState.isValid())
    {
        // Hand the parameters over without the tracker data, so it does not
        // stay inside the live tree and get written back out stale.
        auto parametersOnly = parameterState.createCopy();
        for (auto old = parametersOnly.getChildWithName("TrackerData"); old.isValid();
             old = parametersOnly.getChildWithName("TrackerData"))
            parametersOnly.removeChild(old, nullptr);
        parameters.replaceState(parametersOnly);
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
            cell.command.command = fields[6].getIntValue();
            cell.command.valueX = fields[7].getIntValue();
            cell.command.valueY = fields[8].getIntValue();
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

        settings.slicePointCount = juce::jlimit(2, maxSlices + 1, static_cast<int>(track.getProperty("sliceCount")));

        const auto encoded = track.getProperty("slicePoints").toString();
        auto points = juce::StringArray::fromTokens(encoded, ",", "");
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

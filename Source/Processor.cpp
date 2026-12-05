#include "Processor.h"
#include "Editor.h"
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

// Base64 for the embedded sample data. The sample is stored inside the project
// state so it survives the original file moving, being renamed or deleted. This
// runs only when the Save Sample button is pressed, never during a normal host
// save, which is what made the earlier automatic attempt block the host.
juce::String toBase64(const void* data, size_t numBytes)
{
    const auto* bytes = static_cast<const juce::uint8*>(data);
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    juce::String out;
    out.preallocateBytes(((numBytes + 2) / 3) * 4);

    size_t i = 0;
    while (i + 2 < numBytes)
    {
        const juce::uint32 triple = (static_cast<juce::uint32>(bytes[i]) << 16)
                                  | (static_cast<juce::uint32>(bytes[i + 1]) << 8)
                                  | static_cast<juce::uint32>(bytes[i + 2]);
        out << alphabet[(triple >> 18) & 0x3f] << alphabet[(triple >> 12) & 0x3f]
            << alphabet[(triple >> 6) & 0x3f] << alphabet[triple & 0x3f];
        i += 3;
    }

    if (i < numBytes)
    {
        const auto remaining = numBytes - i;
        juce::uint32 triple = static_cast<juce::uint32>(bytes[i]) << 16;
        if (remaining == 2)
            triple |= static_cast<juce::uint32>(bytes[i + 1]) << 8;

        out << alphabet[(triple >> 18) & 0x3f] << alphabet[(triple >> 12) & 0x3f];
        out << (remaining == 2 ? alphabet[(triple >> 6) & 0x3f] : '=') << '=';
    }

    return out;
}

std::vector<juce::uint8> fromBase64(const juce::String& text)
{
    std::vector<juce::uint8> out;
    auto decode = [](juce::juce_wchar c) -> int
    {
        if (c >= 'A' && c <= 'Z') return static_cast<int>(c - 'A');
        if (c >= 'a' && c <= 'z') return static_cast<int>(c - 'a') + 26;
        if (c >= '0' && c <= '9') return static_cast<int>(c - '0') + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };

    juce::uint32 buffer = 0;
    int bits = 0;
    for (int i = 0; i < text.length(); ++i)
    {
        const auto value = decode(text[i]);
        if (value < 0)
            continue;
        buffer = (buffer << 6) | static_cast<juce::uint32>(value);
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out.push_back(static_cast<juce::uint8>((buffer >> bits) & 0xff));
        }
    }
    return out;
}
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
}

FrankensteinAudioProcessor::~FrankensteinAudioProcessor() = default;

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
        case CmdArpeggio:  return "Arpeggio";
        case CmdGlide:     return "Glide";
        case CmdVolume:    return "Volume";
        case CmdRetrigger: return "Retrigger";
        case CmdVibrato:   return "Vibrato";
        case CmdTremolo:   return "Tremolo";
        case CmdOffset:    return "Offset";
        case CmdPan:       return "Pan";
        case CmdJump:      return "Jump";
        case CmdBreak:     return "Break";
        default:           return "None";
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

    // The audio format readers are registered here rather than in the
    // constructor: doing it at construction made the host's plugin load slow.
    if (!formatsRegistered)
    {
        formatManager.registerBasicFormats();
        formatsRegistered = true;
    }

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

juce::String FrankensteinAudioProcessor::encodeSampleAsBase64(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return {};

    const auto* sample = currentSamples[static_cast<size_t>(channel)].load(std::memory_order_acquire);
    if (sample == nullptr || sample->audio.getNumSamples() <= 0)
        return {};

    const auto numFrames = sample->audio.getNumSamples();
    const auto numChannels = sample->audio.getNumChannels();

    std::vector<float> interleaved(static_cast<size_t>(numFrames) * 2, 0.0f);
    for (int i = 0; i < numFrames; ++i)
    {
        interleaved[static_cast<size_t>(i) * 2] = sample->audio.getSample(0, i);
        interleaved[static_cast<size_t>(i) * 2 + 1] = numChannels > 1 ? sample->audio.getSample(1, i)
                                                                      : sample->audio.getSample(0, i);
    }

    return toBase64(interleaved.data(), interleaved.size() * sizeof(float));
}

bool FrankensteinAudioProcessor::decodeSampleFromBase64(int channel, const juce::String& encoded)
{
    if (channel < 0 || channel >= channelCount || encoded.isEmpty())
        return false;

    const auto bytes = fromBase64(encoded);
    if (bytes.empty() || (bytes.size() % (2 * sizeof(float))) != 0)
        return false;

    const auto numFrames = static_cast<int>(bytes.size() / (2 * sizeof(float)));
    if (numFrames <= 0)
        return false;

    auto sample = std::make_unique<Sample>();
    sample->audio.setSize(2, numFrames, false, false, true);

    // The bytes are read back with memcpy rather than a reinterpret_cast to
    // float*, which would be a strict-aliasing violation and can be miscompiled
    // under optimisation.
    const auto* bytesIn = bytes.data();
    for (int i = 0; i < numFrames; ++i)
    {
        float left = 0.0f;
        float right = 0.0f;
        const auto offset = static_cast<size_t>(i) * 2 * sizeof(float);
        std::memcpy(&left, bytesIn + offset, sizeof(float));
        std::memcpy(&right, bytesIn + offset + sizeof(float), sizeof(float));
        sample->audio.setSample(0, i, left);
        sample->audio.setSample(1, i, right);
    }

    sample->sampleRate = 44100.0;
    sample->name = "embedded sample";

    auto* samplePointer = sample.get();
    {
        const juce::SpinLock::ScopedLockType lock(sampleLock);
        sampleStorage.push_back(std::move(sample));
        currentSamples[static_cast<size_t>(channel)].store(samplePointer, std::memory_order_release);
    }

    sampleMissing[static_cast<size_t>(channel)].store(false, std::memory_order_relaxed);
    return true;
}

void FrankensteinAudioProcessor::embedCurrentSample(int channel)
{
    if (channel < 0 || channel >= channelCount)
        return;

    auto* sample = currentSamples[static_cast<size_t>(channel)].load(std::memory_order_acquire);
    if (sample == nullptr || sample->audio.getNumSamples() <= 0)
    {
        const juce::SpinLock::ScopedLockType lock(embeddedLocks[static_cast<size_t>(channel)]);
        embeddedSamples[static_cast<size_t>(channel)].clear();
        return;
    }

    const auto packed = encodeSampleAsBase64(channel);
    const juce::SpinLock::ScopedLockType lock(embeddedLocks[static_cast<size_t>(channel)]);
    embeddedSamples[static_cast<size_t>(channel)] = packed;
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

void FrankensteinAudioProcessor::applyCommand(Voice& voice, const CommandCell& command, int note)
{
    voice.retriggerRate = 0;
    voice.retriggerRows = 0;
    voice.arpX = 0;
    voice.arpY = 0;
    voice.arpPhase = 0;
    voice.glideTarget = 0.0;
    voice.glideSpeed = 0.0;
    voice.vibratoSpeed = 0;
    voice.vibratoDepth = 0;
    voice.tremoloSpeed = 0;
    voice.tremoloDepth = 0;
    voice.stepGain = 1.0f;
    voice.pan = 0.5f;

    switch (command.command)
    {
        case CmdRetrigger:
            // Exy: y is how many rows the roll lasts, x how many repeats per
            // row. A rate of 0 means no retrigger.
            voice.retriggerRows = juce::jlimit(0, 15, command.valueY);
            voice.retriggerRate = juce::jlimit(0, 15, command.valueX);
            break;

        case CmdArpeggio:
            voice.arpX = juce::jlimit(0, 15, command.valueX);
            voice.arpY = juce::jlimit(0, 15, command.valueY);
            voice.basePlaybackRate = voice.playbackRate;
            break;

        case CmdGlide:
            // Bxx: slide speed. The target is the next note played on this
            // track, which the caller sets.
            voice.glideSpeed = static_cast<double>(juce::jmax(1, command.valueX)) * 0.01;
            break;

        case CmdVibrato:
            voice.vibratoSpeed = juce::jlimit(0, 15, command.valueX);
            voice.vibratoDepth = juce::jlimit(0, 15, command.valueY);
            break;

        case CmdTremolo:
            voice.tremoloSpeed = juce::jlimit(0, 15, command.valueX);
            voice.tremoloDepth = juce::jlimit(0, 15, command.valueY);
            break;

        case CmdVolume:
            voice.stepGain = static_cast<float>(juce::jlimit(0, 127, command.valueX * 8 + command.valueY)) / 127.0f;
            break;

        case CmdPan:
            voice.pan = static_cast<float>(juce::jlimit(0, 255, command.valueX * 16 + command.valueY)) / 255.0f;
            break;

        case CmdStretch:
            // Txy: x is how much longer the slice should last (00 = untouched),
            // y the grain size. Grains are the source read in one window, so a
            // smaller y smears less but needs more overlap to stay smooth.
            if (command.valueX > 0)
            {
                voice.grainStretchRatio = 1.0 + static_cast<double>(command.valueX) / 8.0;
                const auto grainSourceFrames = juce::jmax(64.0, static_cast<double>(voice.endSample - voice.startSample)
                                                               * (static_cast<double>(juce::jmax(1, command.valueY)) / 64.0));
                voice.grainLengthFrames = juce::jmin(grainSourceFrames,
                                                     static_cast<double>(voice.endSample - voice.startSample));
                voice.grainReadPosition = static_cast<double>(voice.startSample);
                voice.grainPhase = 0.0;
            }
            break;

        default:
            break;
    }

    juce::ignoreUnused(note);
}

void FrankensteinAudioProcessor::beginLine(int absoluteLine, int sampleOffset, juce::MidiBuffer& outputMidi)
{
    const auto patternIndex = getCurrentPattern();
    const auto length = getPatternLength();
    const auto line = ((absoluteLine % length) + length) % length;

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

        // An effect belongs to the note that carries it. It is applied when
        // that note starts, below - not pushed onto every voice already
        // sounding on this track, which is what made one line's effect spread
        // across every note on the track.

        if (cell.note < 0 || muted)
            continue;

        outputMidi.addEvent(juce::MidiMessage::noteOn(channel + 1, cell.note, static_cast<juce::uint8>(cell.velocity)), sampleOffset);
        activeMidiNotes[trackIndex] = cell.note;

        auto* sample = currentSamples[trackIndex].load(std::memory_order_acquire);
        if (sample == nullptr || sample->audio.getNumSamples() <= 0)
            continue;

        auto settings = getSampleSettings(channel);
        const auto totalFrames = sample->audio.getNumSamples();
        const auto sliceCount = juce::jmax(1, settings.slicePointCount - 1);
        const auto slice = juce::jlimit(0, sliceCount - 1, cell.slice);

        const auto regionStart = juce::jlimit(0, totalFrames - 1, settings.startFrame);
        const auto regionEnd = juce::jlimit(regionStart + 1, totalFrames, settings.endFrame > 0 ? settings.endFrame : totalFrames);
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

        // Stretch is cleared per note and only set when a Txy arrives, so a
        // stretched note does not leak into the next one on this track.
        voice.grainReadPosition = static_cast<double>(start);
        voice.grainStretchRatio = 1.0;
        voice.grainLengthFrames = 0.0;
        voice.grainPhase = 0.0;

        const auto semitoneOffset = static_cast<double>(cell.note - 60 + settings.tuneSemitones)
                                  + static_cast<double>(settings.tuneCents) / 100.0;
        const auto semitoneRatio = std::pow(2.0, semitoneOffset / 12.0);
        voice.playbackRate = juce::jlimit(0.03125, 16.0, sample->sampleRate / preparedSampleRate * semitoneRatio);

        voice.velocity = static_cast<float>(cell.velocity) / 127.0f;
        voice.position = settings.reverse ? static_cast<double>(end - 1)
                                          : static_cast<double>(start);
        voice.sourceFinished = false;

        // The line's command belongs to this note and is applied here.
        applyCommand(voice, cell.command, cell.note);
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

void FrankensteinAudioProcessor::renderVoice(Voice& voice, float trackGain, double hostSampleRate,
                                             float& left, float& right)
{
    if (!voice.active || voice.sample == nullptr)
        return;

    const auto& audio = voice.sample->audio;
    auto inputLeft = 0.0f;
    auto inputRight = 0.0f;

    if (!voice.sourceFinished && voice.position >= static_cast<double>(voice.startSample)
        && voice.position < static_cast<double>(voice.endSample) && hostSampleRate > 0.0)
    {
        const auto index = juce::jlimit(voice.startSample, voice.endSample - 1,
                                        static_cast<int>(voice.position));
        const auto nextIndex = juce::jmin(index + 1, voice.endSample - 1);
        const auto frameFraction = static_cast<float>(voice.position - static_cast<double>(index));

        // Trim fades, measured in frames from the trim points.
        auto fade = 1.0f;
        const auto framesFromStart = static_cast<float>(index - voice.settingsStart);
        const auto framesToEnd = static_cast<float>(voice.settingsEnd - index);
        if (voice.settingsFadeIn > 0.0f && framesFromStart < voice.settingsFadeIn)
            fade *= juce::jlimit(0.0f, 1.0f, framesFromStart / voice.settingsFadeIn);
        if (voice.settingsFadeOut > 0.0f && framesToEnd < voice.settingsFadeOut)
            fade *= juce::jlimit(0.0f, 1.0f, framesToEnd / voice.settingsFadeOut);

        // Tremolo: volume modulation. Speed sets the rate, depth how far it
        // swings. Applied as a multiplier around unity.
        auto tremolo = 1.0f;
        if (voice.tremoloSpeed > 0 && voice.tremoloDepth > 0)
        {
            const auto rate = static_cast<double>(voice.tremoloSpeed) * 2.0;
            const auto swing = static_cast<float>(voice.tremoloDepth) / 15.0f;
            tremolo = 1.0f - swing * 0.5f
                    + swing * 0.5f * static_cast<float>(std::sin(voice.modulationPhase * rate));
        }

        const auto gain = voice.velocity * trackGain * voice.settingsGain * fade * voice.stepGain * tremolo;
        inputLeft = juce::jmap(frameFraction, audio.getSample(0, index), audio.getSample(0, nextIndex)) * gain;
        inputRight = juce::jmap(frameFraction, audio.getSample(1, index), audio.getSample(1, nextIndex)) * gain;

        // Vibrato: pitch modulation, folded into the rate the read head moves
        // at, so it bends the note rather than re-reading the sample.
        auto advanceRate = voice.playbackRate;
        if (voice.vibratoSpeed > 0 && voice.vibratoDepth > 0)
        {
            const auto rate = static_cast<double>(voice.vibratoSpeed) * 2.0;
            const auto depth = static_cast<double>(voice.vibratoDepth) / 15.0 * 0.06;
            advanceRate *= 1.0 + depth * std::sin(voice.modulationPhase * rate);
        }

        // Glide: slide towards the target rate over the row.
        if (voice.glideSpeed > 0.0 && voice.glideTarget > 0.0)
        {
            if (voice.playbackRate < voice.glideTarget)
                voice.playbackRate = juce::jmin(voice.glideTarget, voice.playbackRate + voice.glideSpeed);
            else if (voice.playbackRate > voice.glideTarget)
                voice.playbackRate = juce::jmax(voice.glideTarget, voice.playbackRate - voice.glideSpeed);
            advanceRate = voice.playbackRate;
        }

        // Arpeggio: step the rate through two intervals on this line.
        if (voice.arpX > 0 || voice.arpY > 0)
        {
            const auto phase = voice.arpPhase % 3;
            const auto semitones = phase == 0 ? 0 : (phase == 1 ? voice.arpX : voice.arpY);
            advanceRate = voice.basePlaybackRate * std::pow(2.0, static_cast<double>(semitones) / 12.0);
            ++voice.arpPhase;
        }

        voice.modulationPhase += 1.0 / juce::jmax(1.0, hostSampleRate);

        voice.position += advanceRate;

        // Granular stretch: the read pointer walks the slice slower than the
        // output plays, and grains are windowed with a Hann shape so the seams
        // between them are inaudible. Overlap is half a grain, which is the
        // usual trade between smoothness and cost.
        if (voice.grainStretchRatio > 1.0 && voice.grainLengthFrames > 0.0)
        {
            const auto windowLength = voice.grainLengthFrames;
            const auto hopLength = windowLength * 0.5;
            const auto sliceStart = static_cast<double>(voice.startSample);
            const auto sliceEnd = static_cast<double>(voice.endSample);
            const auto sliceLength = juce::jmax(1.0, sliceEnd - sliceStart);

            voice.grainPhase += 1.0;
            if (voice.grainPhase >= hopLength)
            {
                voice.grainPhase -= hopLength;
                voice.grainReadPosition += hopLength / voice.grainStretchRatio;
                if (voice.grainReadPosition >= sliceEnd)
                    voice.grainReadPosition -= sliceLength;
                if (voice.grainReadPosition < sliceStart)
                    voice.grainReadPosition = sliceStart;
            }

            auto grainLeft = 0.0f;
            auto grainRight = 0.0f;
            auto windowTotal = 0.0f;
            for (int grain = 0; grain < 2; ++grain)
            {
                const auto offset = voice.grainReadPosition - (grain == 0 ? 0.0 : hopLength);
                auto source = offset;
                if (source < sliceStart)
                    source += sliceLength;
                if (source < sliceStart || source >= sliceEnd)
                    continue;

                const auto progress = juce::jlimit(0.0, 1.0, voice.grainPhase / juce::jmax(1.0, windowLength));
                const auto window = 0.5 - 0.5 * std::cos(2.0 * juce::MathConstants<double>::pi * progress);

                const auto readIndex = juce::jlimit(voice.startSample, voice.endSample - 1, static_cast<int>(source));
                const auto readNext = juce::jmin(readIndex + 1, voice.endSample - 1);
                const auto readFraction = static_cast<float>(source - static_cast<double>(readIndex));

                grainLeft += juce::jmap(readFraction, audio.getSample(0, readIndex), audio.getSample(0, readNext)) * static_cast<float>(window);
                grainRight += juce::jmap(readFraction, audio.getSample(1, readIndex), audio.getSample(1, readNext)) * static_cast<float>(window);
                windowTotal += static_cast<float>(window);
            }

            if (windowTotal > 0.0f)
            {
                // Replace the straight read with the grain mix for this sample.
                inputLeft = grainLeft / windowTotal * gain;
                inputRight = grainRight / windowTotal * gain;
            }
        }

        // Publish the playback readout for the waveform highlight. The frame is
        // mapped against the trim region through the slice points, so a
        // hand-dragged slice lights correctly rather than by equal division.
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
            // Retrigger: restart the note from where it began, for as many
            // repeats as the command asked for, then stop repeating.
            if (voice.retriggerRate > 0 && voice.retriggerCount > 0)
            {
                --voice.retriggerCount;
                voice.position = static_cast<double>(voice.retriggerStartFrame);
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

    // Panning: constant-power spread across the two outputs.
    if (voice.pan != 0.5f)
    {
        const auto angle = voice.pan * juce::MathConstants<float>::halfPi;
        inputLeft *= std::cos(angle);
        inputRight *= std::sin(angle);
    }

    if (voice.sourceFinished && !voice.settingsLoop && voice.retriggerCount <= 0)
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
                    renderVoice(voice, trackGains[static_cast<size_t>(channel)], preparedSampleRate, mixedLeft, mixedRight);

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
            beginLine(nextLine, sampleIndex, generatedMidi);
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

        // The packed sample audio, if the user has pressed SAVE SAMPLE for
        // this track. Empty otherwise, and then nothing extra is written and
        // the project behaves exactly as it did before.
        {
            const juce::SpinLock::ScopedLockType lock(embeddedLocks[static_cast<size_t>(channel)]);
            const auto& packed = embeddedSamples[static_cast<size_t>(channel)];
            if (packed.isNotEmpty())
                track.setProperty("embeddedSample", packed, nullptr);
        }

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
    if (parameterState.isValid())
        parameters.replaceState(parameterState);

    auto tracker = state.getChildWithName("TrackerData");
    if (!tracker.isValid())
        return;

    {
        const juce::SpinLock::ScopedLockType lock(patternLock);
        for (auto& pattern : patternBank)
            for (auto& track : pattern)
                for (auto& cell : track)
                    cell = {};

        const auto encoded = tracker.getProperty("cells").toString();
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

        // The settings go in before anything is loaded, so LOOP SLICE, the
        // trim, the gain and the tune survive even when no audio is found.
        setSampleSettings(channel, settings);

        // A packed sample travels with the project, so it is preferred over
        // the file path: the path may no longer resolve, and the audio is
        // right here. Keep a copy so the next save passes it on, then unpack.
        const auto packed = track.getProperty("embeddedSample").toString();
        if (packed.isNotEmpty())
        {
            {
                const juce::SpinLock::ScopedLockType lock(embeddedLocks[static_cast<size_t>(channel)]);
                embeddedSamples[static_cast<size_t>(channel)] = packed;
            }
            decodeSampleFromBase64(channel, packed);
            setSampleSettings(channel, settings);
            continue;
        }

        // Otherwise the audio is a best-effort upgrade from the file, which
        // leaves the settings alone and reports the audio missing when it
        // cannot be opened.
        if (path.isNotEmpty())
        {
            const juce::File file(path);
            if (file.existsAsFile())
            {
                juce::String error;
                loadSample(channel, file, error, false);
                setSampleSettings(channel, settings);
            }
            else
            {
                sampleMissing[static_cast<size_t>(channel)].store(true, std::memory_order_relaxed);
            }
        }
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new FrankensteinAudioProcessor();
}

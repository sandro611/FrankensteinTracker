#include "Processor.h"
#include "Editor.h"
#include <cmath>
#include <memory>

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
    }
    for (auto& settings : sampleSettings)
        buildEqualSlicePoints(settings, 16);
    initialiseEmptyPatterns();
}

FrankensteinAudioProcessor::~FrankensteinAudioProcessor() = default;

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

juce::String FrankensteinAudioProcessor::effectParameterName(int effect, int paramIndex)
{
    if (paramIndex < 0 || paramIndex >= effectParamCount - 1)
        return {};

    switch (effect)
    {
        case echoEffect:
            return paramIndex == 0 ? "DELAY" : (paramIndex == 1 ? "FEEDBACK" : "SPREAD");
        case reverbEffect:
            return paramIndex == 0 ? "SIZE" : (paramIndex == 1 ? "DAMP" : "SPREAD");
        case distortionEffect:
            return paramIndex == 0 ? "DRIVE" : (paramIndex == 1 ? "TONE" : "LEVEL");
        case granularEffect:
            return paramIndex == 0 ? "GRAIN" : (paramIndex == 1 ? "SPRAY" : "SHIMMER");
        case reverseEffect:
            return paramIndex == 0 ? "XFADE" : (paramIndex == 1 ? "PRE" : "LEVEL");
        default:
            return "PARAM " + juce::String(paramIndex + 1);
    }
}

double FrankensteinAudioProcessor::scaleParam(int value, double minimum, double maximum, bool logarithmic)
{
    const auto normalised = juce::jlimit(0.0, 1.0, static_cast<double>(juce::jlimit(0, 127, value)) / 127.0);
    if (logarithmic && minimum > 0.0)
        return minimum * std::pow(maximum / minimum, normalised);
    return minimum + (maximum - minimum) * normalised;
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

    // Size the delay lines once, without a zeroing pass. resize() only does the
    // allocation; every buffer is written before it is read, so there is no
    // need to spend the load time clearing them.
    if (voices[0][0].delayLeft.size() != static_cast<size_t>(delayBufferSize))
    {
        for (auto& trackVoices : voices)
        {
            for (auto& voice : trackVoices)
            {
                voice.delayLeft.resize(static_cast<size_t>(delayBufferSize));
                voice.delayRight.resize(static_cast<size_t>(delayBufferSize));
                voice.active = false;
            }
        }
    }
    else
    {
        for (auto& trackVoices : voices)
            for (auto& voice : trackVoices)
                voice.active = false;
    }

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
    for (auto& slot : cell.effects)
    {
        slot.effect = juce::jlimit(noEffect, granularEffect, slot.effect);
        slot.amount = juce::jlimit(0, 127, slot.amount);
        for (auto& param : slot.params)
            param = juce::jlimit(0, 127, param);
    }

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

juce::String FrankensteinAudioProcessor::getSamplePath(int channel) const
{
    if (channel < 0 || channel >= channelCount)
        return {};
    const juce::SpinLock::ScopedLockType lock(sampleLock);
    return samplePaths[static_cast<size_t>(channel)];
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

void FrankensteinAudioProcessor::setVoiceEffect(Voice& voice, int slot, int effect, int amount,
                                               const std::array<int, effectParamCount - 1>& params)
{
    slot = juce::jlimit(0, effectSlots - 1, slot);
    effect = juce::jlimit(noEffect, granularEffect, effect);
    amount = juce::jlimit(0, 127, amount);

    const auto previousEffect = voice.slotEffect[static_cast<size_t>(slot)];

    if (previousEffect != effect)
    {
        if (!voice.delayLeft.empty())
            voice.delayLeft.assign(voice.delayLeft.size(), 0.0f);
        if (!voice.delayRight.empty())
            voice.delayRight.assign(voice.delayRight.size(), 0.0f);
        voice.delayWrite = 0;
        voice.tailSamples = 0;
    }

    voice.slotEffect[static_cast<size_t>(slot)] = effect;
    voice.slotAmount[static_cast<size_t>(slot)] = amount;
    for (int i = 0; i < effectParamCount - 1; ++i)
        voice.slotParams[static_cast<size_t>(slot)][static_cast<size_t>(i)] = juce::jlimit(0, 127, params[static_cast<size_t>(i)]);

    auto delayLength = 2048;
    for (int i = 0; i < effectSlots; ++i)
    {
        const auto slotEffect = voice.slotEffect[static_cast<size_t>(i)];
        const auto slotAmount = voice.slotAmount[static_cast<size_t>(i)];
        const auto slotParams = voice.slotParams[static_cast<size_t>(i)];

        if (slotEffect == echoEffect)
        {
            const auto frames = static_cast<int>(scaleParam(slotParams[0], 256.0, 13930.0, true));
            delayLength = juce::jmax(delayLength, juce::jlimit(512, delayBufferSize, juce::jmax(frames, 2500 + slotAmount * 90)));
        }
        else if (slotEffect == reverbEffect)
        {
            const auto frames = static_cast<int>(scaleParam(slotParams[0], 700.0, 14000.0, true)) + slotAmount * 10;
            delayLength = juce::jmax(delayLength, juce::jlimit(512, delayBufferSize, frames));
        }
    }

    voice.delayLength = juce::jlimit(512, delayBufferSize, delayLength);
    voice.delayWrite %= voice.delayLength;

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

        const auto semitoneOffset = static_cast<double>(cell.note - 60 + settings.tuneSemitones)
                                  + static_cast<double>(settings.tuneCents) / 100.0;
        const auto semitoneRatio = std::pow(2.0, semitoneOffset / 12.0);
        voice.playbackRate = juce::jlimit(0.03125, 16.0, sample->sampleRate / preparedSampleRate * semitoneRatio);

        voice.velocity = static_cast<float>(cell.velocity) / 127.0f;
        voice.position = (cell.effects[0].effect == reverseEffect) != settings.reverse
                       ? static_cast<double>(end - 1)
                       : static_cast<double>(start);
        voice.sourceFinished = false;
        voice.grainAge = 0;
        voice.tailSamples = 0;
        voice.delayWrite = 0;
        if (!voice.delayLeft.empty())
            voice.delayLeft.assign(voice.delayLeft.size(), 0.0f);
        if (!voice.delayRight.empty())
            voice.delayRight.assign(voice.delayRight.size(), 0.0f);
        voice.reverseRamp = 0.0;
        for (int slot = 0; slot < effectSlots; ++slot)
        {
            voice.slotEffect[static_cast<size_t>(slot)] = noEffect;
            voice.slotAmount[static_cast<size_t>(slot)] = 64;
            voice.slotParams[static_cast<size_t>(slot)] = { { 64, 64, 64 } };
        }

        for (int slot = 0; slot < effectSlots; ++slot)
            setVoiceEffect(voice, slot, cell.effects[static_cast<size_t>(slot)].effect,
                           cell.effects[static_cast<size_t>(slot)].amount,
                           cell.effects[static_cast<size_t>(slot)].params);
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

void FrankensteinAudioProcessor::renderVoice(Voice& voice, float trackGain, double hostSampleRate, float& left, float& right)
{
    if (!voice.active || voice.sample == nullptr)
        return;

    const auto& audio = voice.sample->audio;
    auto inputLeft = 0.0f;
    auto inputRight = 0.0f;

    auto reverse = false;
    auto granular = false;
    auto granularAmount = 64;
    auto granularGrain = 64;
    auto granularSpray = 64;
    auto granularShimmer = 64;
    auto reverseCrossfade = 64;

    for (int slot = 0; slot < effectSlots; ++slot)
    {
        const auto slotEffect = voice.slotEffect[static_cast<size_t>(slot)];
        const auto slotParams = voice.slotParams[static_cast<size_t>(slot)];

        if (slotEffect == reverseEffect && !reverse)
        {
            reverse = true;
            reverseCrossfade = slotParams[0];
        }
        else if (slotEffect == granularEffect && !granular)
        {
            granular = true;
            granularAmount = voice.slotAmount[static_cast<size_t>(slot)];
            granularGrain = slotParams[0];
            granularSpray = slotParams[1];
            granularShimmer = slotParams[2];
        }
    }

    if (!voice.sourceFinished && voice.position >= static_cast<double>(voice.startSample)
        && voice.position < static_cast<double>(voice.endSample) && hostSampleRate > 0.0)
    {
        auto readPosition = voice.position;
        auto grainWindow = 1.0f;
        const auto sourceLength = voice.endSample - voice.startSample;

        if (granular && sourceLength > 1)
        {
            const auto grainLength = juce::jmax(64, static_cast<int>(scaleParam(granularGrain, 0.02, 0.35) * hostSampleRate));
            const auto grain = voice.grainAge / grainLength;
            const auto grainOffset = voice.grainAge % grainLength;
            const auto sprayRange = juce::jmax(1, static_cast<int>(scaleParam(granularSpray, 1.0, static_cast<double>(sourceLength))));
            const auto hop = (grain * (sprayRange + granularAmount * 17)) % sourceLength;
            const auto sourceOffset = (hop + juce::roundToInt(static_cast<float>(grainOffset) * static_cast<float>(voice.playbackRate))) % sourceLength;
            readPosition = static_cast<double>(voice.startSample + sourceOffset);
            const auto phase = static_cast<float>(grainOffset) / static_cast<float>(grainLength);
            grainWindow = 0.5f - 0.5f * std::cos(juce::MathConstants<float>::twoPi * phase);

            const auto shimmer = scaleParam(granularShimmer, 0.0, 0.45);
            grainWindow *= static_cast<float>(1.0 - shimmer * 0.5 * (1.0 - std::cos(juce::MathConstants<float>::twoPi * phase * 0.5f)));
            ++voice.grainAge;
        }

        const auto index = juce::jlimit(voice.startSample, voice.endSample - 1, static_cast<int>(readPosition));
        const auto nextIndex = juce::jmin(index + 1, voice.endSample - 1);
        const auto fraction = static_cast<float>(readPosition - static_cast<double>(index));

        auto fade = 1.0f;
        const auto framesFromStart = static_cast<float>(index - voice.settingsStart);
        const auto framesToEnd = static_cast<float>(voice.settingsEnd - index);
        if (voice.settingsFadeIn > 0.0f && framesFromStart < voice.settingsFadeIn)
            fade *= juce::jlimit(0.0f, 1.0f, framesFromStart / voice.settingsFadeIn);
        if (voice.settingsFadeOut > 0.0f && framesToEnd < voice.settingsFadeOut)
            fade *= juce::jlimit(0.0f, 1.0f, framesToEnd / voice.settingsFadeOut);

        if (reverse)
        {
            const auto crossfadeFrames = scaleParam(reverseCrossfade, 0.0, 2000.0);
            if (crossfadeFrames > 1.0)
            {
                voice.reverseRamp = juce::jmin(crossfadeFrames, voice.reverseRamp + 1.0);
                fade *= static_cast<float>(voice.reverseRamp / crossfadeFrames);
            }
        }

        const auto gain = voice.velocity * trackGain * grainWindow * voice.settingsGain * fade;
        inputLeft = juce::jmap(fraction, audio.getSample(0, index), audio.getSample(0, nextIndex)) * gain;
        inputRight = juce::jmap(fraction, audio.getSample(1, index), audio.getSample(1, nextIndex)) * gain;

        // One advance per sample, then a single wrap or stop. O(1): earlier
        // revisions stepped towards the slice edge in a loop here, which spun
        // the audio thread and froze the host on transport start.
        voice.position += reverse ? -voice.playbackRate : voice.playbackRate;

        if (voice.position < static_cast<double>(voice.startSample)
            || voice.position >= static_cast<double>(voice.endSample))
        {
            if (voice.settingsLoop)
                voice.position = reverse ? static_cast<double>(voice.endSample - 1)
                                         : static_cast<double>(voice.startSample);
            else
                voice.sourceFinished = true;
        }
    }
    else
    {
        voice.sourceFinished = true;
    }

    auto outputLeft = inputLeft;
    auto outputRight = inputRight;

    for (int slotIndex = 0; slotIndex < effectSlots; ++slotIndex)
    {
        const auto index = static_cast<size_t>(slotIndex);
        const auto effect = voice.slotEffect[index];
        const auto amount = voice.slotAmount[index];
        const auto params = voice.slotParams[index];

        if (effect != echoEffect && effect != reverbEffect)
            continue;

        if (voice.delayLeft.empty() || voice.delayRight.empty())
            continue;

        const auto halfWrite = (voice.delayWrite + (slotIndex == 0 ? 0 : voice.delayLength / 2)) % voice.delayLength;

        const auto readOffset = effect == echoEffect
            ? static_cast<int>(scaleParam(params[0], 256.0, static_cast<double>(voice.delayLength) - 1.0, true))
            : static_cast<int>(scaleParam(params[0], 512.0, static_cast<double>(voice.delayLength) - 1.0, true));

        const auto readIndex = (halfWrite - juce::jlimit(1, voice.delayLength - 1, readOffset) + voice.delayLength) % voice.delayLength;

        const auto echo = effect == echoEffect;
        const auto feedbackParam = params[1];
        const auto spread = scaleParam(params[2], 0.0, 0.8);

        auto delayedLeft = voice.delayLeft[static_cast<size_t>(readIndex)];
        auto delayedRight = voice.delayRight[static_cast<size_t>(readIndex)];

        if (!echo)
        {
            const auto damping = scaleParam(feedbackParam, 0.05, 0.85);
            delayedLeft = static_cast<float>(delayedLeft * (1.0f - damping * 0.5f)
                                             + voice.delayLeft[static_cast<size_t>((readIndex + 1) % voice.delayLength)] * damping * 0.5f);
            delayedRight = static_cast<float>(delayedRight * (1.0f - damping * 0.5f)
                                              + voice.delayRight[static_cast<size_t>((readIndex + 1) % voice.delayLength)] * damping * 0.5f);
        }

        const auto feedback = echo
            ? 0.10f + static_cast<float>(feedbackParam) / 127.0f * 0.72f
            : 0.20f + static_cast<float>(amount) / 127.0f * 0.60f;
        const auto wet = echo
            ? 0.15f + static_cast<float>(amount) / 127.0f * 0.55f
            : 0.18f + static_cast<float>(amount) / 127.0f * 0.60f;

        const auto wetLeft = static_cast<float>(delayedLeft * (1.0f - spread) + delayedRight * spread);
        const auto wetRight = static_cast<float>(delayedRight * (1.0f - spread) + delayedLeft * spread);

        voice.delayLeft[static_cast<size_t>(halfWrite)] = outputLeft + wetLeft * feedback;
        voice.delayRight[static_cast<size_t>(halfWrite)] = outputRight + wetRight * feedback;
        outputLeft = outputLeft * (1.0f - wet) + wetLeft * wet;
        outputRight = outputRight * (1.0f - wet) + wetRight * wet;

        if (voice.sourceFinished)
            ++voice.tailSamples;
    }

    voice.delayWrite = (voice.delayWrite + 1) % voice.delayLength;

    for (int slotIndex = 0; slotIndex < effectSlots; ++slotIndex)
    {
        const auto index = static_cast<size_t>(slotIndex);
        if (voice.slotEffect[index] != distortionEffect)
            continue;

        const auto params = voice.slotParams[index];
        const auto drive = scaleParam(params[0], 1.0, 24.0) * (0.5 + static_cast<float>(voice.slotAmount[index]) / 127.0f);
        const auto tone = scaleParam(params[1], 0.05, 1.0);
        const auto level = scaleParam(params[2], 0.0, 1.4);

        auto shapedLeft = std::tanh(outputLeft * static_cast<float>(drive));
        auto shapedRight = std::tanh(outputRight * static_cast<float>(drive));

        shapedLeft = static_cast<float>(shapedLeft * tone + outputLeft * (1.0f - tone));
        shapedRight = static_cast<float>(shapedRight * tone + outputRight * (1.0f - tone));

        outputLeft = shapedLeft * static_cast<float>(level);
        outputRight = shapedRight * static_cast<float>(level);
    }

    const auto usesDelay = voice.slotEffect[0] == echoEffect || voice.slotEffect[0] == reverbEffect
                        || voice.slotEffect[1] == echoEffect || voice.slotEffect[1] == reverbEffect;

    if (voice.sourceFinished && voice.settingsLoop)
    {
        // A looping slice never ends, so nothing to do here.
    }
    else if (voice.sourceFinished && !usesDelay)
    {
        voice.active = false;
    }
    else if (voice.sourceFinished && voice.tailSamples > voice.delayLength * 7)
    {
        voice.active = false;
    }

    left += outputLeft;
    right += outputRight;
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
        if (auto* playHead = getPlayHead())
        {
            if (const auto position = playHead->getPosition())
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
                    renderVoice(voice, trackGains[static_cast<size_t>(channel)], preparedSampleRate, mixedLeft, mixedRight);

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

                    const auto hasEffect = cell.effects[0].effect != noEffect
                                        || cell.effects[1].effect != noEffect;
                    if (cell.note < 0 && !hasEffect)
                        continue;

                    encoded << pattern << ':' << track << ':' << line
                            << ':' << cell.note << ':' << cell.velocity << ':' << cell.slice;
                    for (const auto& slot : cell.effects)
                    {
                        encoded << ':' << slot.effect << ':' << slot.amount;
                        for (const auto& param : slot.params)
                            encoded << ':' << param;
                    }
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
        track.setProperty("samplePath", getSamplePath(channel), nullptr);
        track.setProperty("slices", getSliceCount(channel), nullptr);
        track.setProperty("startFrame", settings.startFrame, nullptr);
        track.setProperty("endFrame", settings.endFrame, nullptr);
        track.setProperty("gain", settings.gain, nullptr);
        track.setProperty("fadeIn", settings.fadeInFrames, nullptr);
        track.setProperty("fadeOut", settings.fadeOutFrames, nullptr);
        track.setProperty("reverseSample", settings.reverse, nullptr);
        track.setProperty("normalize", settings.normalize, nullptr);
        track.setProperty("loopSlices", settings.loopSlices, nullptr);
        track.setProperty("tuneSemitones", settings.tuneSemitones, nullptr);
        track.setProperty("tuneCents", settings.tuneCents, nullptr);

        juce::String points;
        for (int i = 0; i < settings.slicePointCount; ++i)
            points << juce::String(settings.slicePoints[static_cast<size_t>(i)], 6) << ',';
        track.setProperty("slicePoints", points, nullptr);

        tracker.addChild(track, -1, nullptr);
    }

    state.addChild(tracker, -1, nullptr);
    if (auto xml = state.createXml())
        copyXmlToBinary(*xml, destinationData);
}

void FrankensteinAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary(data, sizeInBytes))
    {
        auto state = juce::ValueTree::fromXml(*xml);
        if (!state.isValid())
            return;

        std::array<juce::String, channelCount> paths {};
        std::array<SampleSettings, channelCount> savedSettings {};
        for (int channel = 0; channel < channelCount; ++channel)
            buildEqualSlicePoints(savedSettings[static_cast<size_t>(channel)], 16);

        const auto tracker = state.getChildWithName("TrackerData");
        if (tracker.isValid())
        {
            // Each stored entry carries its own coordinates, so the restore
            // walks only the cells that were written rather than all 16,384 of
            // them. On an empty project that is no work at all.
            const auto tokens = juce::StringArray::fromTokens(tracker.getProperty("cells").toString(), ",", {});
            {
                const juce::SpinLock::ScopedLockType lock(patternLock);
                for (auto& pattern : patternBank)
                    for (auto& track : pattern)
                        for (auto& cell : track)
                            cell = {};

                for (const auto& token : tokens)
                {
                    if (token.isEmpty())
                        continue;

                    const auto fields = juce::StringArray::fromTokens(token, ":", {});
                    if (fields.size() < 6)
                        continue;

                    const auto pattern = fields[0].getIntValue();
                    const auto track = fields[1].getIntValue();
                    const auto line = fields[2].getIntValue();
                    if (pattern < 0 || pattern >= patternCount
                        || track < 0 || track >= channelCount
                        || line < 0 || line >= lineCount)
                        continue;

                    auto& cell = patternBank[static_cast<size_t>(pattern)]
                                           [static_cast<size_t>(track)]
                                           [static_cast<size_t>(line)];

                    cell.note = juce::jlimit(-1, 127, fields[3].getIntValue());
                    cell.velocity = juce::jlimit(1, 127, fields[4].getIntValue());
                    cell.slice = juce::jlimit(0, 31, fields[5].getIntValue());

                    for (int slot = 0; slot < effectSlots; ++slot)
                    {
                        const auto base = 6 + slot * effectParamCount;
                        if (fields.size() > base + 1)
                        {
                            cell.effects[static_cast<size_t>(slot)].effect =
                                juce::jlimit(noEffect, granularEffect, fields[base].getIntValue());
                            cell.effects[static_cast<size_t>(slot)].amount =
                                juce::jlimit(0, 127, fields[base + 1].getIntValue());
                        }
                        for (int prm = 0; prm < effectParamCount - 1; ++prm)
                        {
                            if (fields.size() > base + 2 + prm)
                                cell.effects[static_cast<size_t>(slot)].params[static_cast<size_t>(prm)] =
                                    juce::jlimit(0, 127, fields[base + 2 + prm].getIntValue());
                        }
                    }
                }
            }

            for (int child = 0; child < tracker.getNumChildren(); ++child)
            {
                const auto track = tracker.getChild(child);
                if (!track.hasType("Track"))
                    continue;

                const auto channel = juce::jlimit(0, channelCount - 1, static_cast<int>(track.getProperty("index", 0)));
                const auto index = static_cast<size_t>(channel);
                paths[index] = track.getProperty("samplePath").toString();

                auto& settings = savedSettings[index];
                settings.startFrame = static_cast<int>(track.getProperty("startFrame", 0));
                settings.endFrame = static_cast<int>(track.getProperty("endFrame", 0));
                settings.gain = static_cast<float>(static_cast<double>(track.getProperty("gain", 1.0f)));
                settings.fadeInFrames = static_cast<float>(static_cast<double>(track.getProperty("fadeIn", 0.0f)));
                settings.fadeOutFrames = static_cast<float>(static_cast<double>(track.getProperty("fadeOut", 0.0f)));
                settings.reverse = static_cast<bool>(track.getProperty("reverseSample", false));
                settings.normalize = static_cast<bool>(track.getProperty("normalize", false));
                settings.loopSlices = static_cast<bool>(track.getProperty("loopSlices", true));
                settings.tuneSemitones = juce::jlimit(-24, 24, static_cast<int>(track.getProperty("tuneSemitones", 0)));
                settings.tuneCents = juce::jlimit(-100, 100, static_cast<int>(track.getProperty("tuneCents", 0)));

                const auto savedSliceCount = juce::jlimit(1, maxSlices, static_cast<int>(track.getProperty("slices", 16)));
                buildEqualSlicePoints(settings, savedSliceCount);

                const auto pointTokens = juce::StringArray::fromTokens(track.getProperty("slicePoints").toString(), ",", {});
                if (pointTokens.size() >= 2)
                {
                    const auto count = juce::jmin(pointTokens.size(), maxSlices + 1);
                    for (int i = 0; i < count; ++i)
                        settings.slicePoints[static_cast<size_t>(i)] = juce::jlimit(0.0f, 1.0f, pointTokens[i].getFloatValue());
                    settings.slicePointCount = count;
                    settings.slicePoints[0] = 0.0f;
                    settings.slicePoints[static_cast<size_t>(count - 1)] = 1.0f;
                }
            }
            state.removeChild(tracker, nullptr);
        }

        parameters.replaceState(state);

        // The sample files are re-read here. With nothing loaded this loop does
        // no file work at all.
        for (int channel = 0; channel < channelCount; ++channel)
        {
            const auto index = static_cast<size_t>(channel);
            const auto path = paths[index];
            currentSamples[index].store(nullptr, std::memory_order_release);
            {
                const juce::SpinLock::ScopedLockType lock(sampleLock);
                samplePaths[index] = path;
            }
            if (path.isNotEmpty())
            {
                // The readers must be registered before any file is opened.
                // Restoring state can happen before prepareToPlay, and without
                // this the sample reads as an unopenable file and is dropped
                // silently.
                if (!formatsRegistered)
                {
                    formatManager.registerBasicFormats();
                    formatsRegistered = true;
                }

                juce::String error;
                if (!loadSample(channel, juce::File(path), error))
                {
                    // Keep the path so the sample comes back if the file
                    // reappears, and say so rather than failing quietly.
                    DBG("FrankensteinTracker: could not reload sample " << path << " - " << error);
                }
            }

            // Applied last, and explicitly: loadSample rebuilds parts of the
            // settings block, so the saved values must land after everything
            // that touches them. This is what kept Loop Slices coming back on.
            auto restored = savedSettings[index];
            restored.loopSlices = savedSettings[index].loopSlices;
            restored.startFrame = savedSettings[index].startFrame;
            restored.endFrame = savedSettings[index].endFrame;
            restored.gain = savedSettings[index].gain;
            restored.fadeInFrames = savedSettings[index].fadeInFrames;
            restored.fadeOutFrames = savedSettings[index].fadeOutFrames;
            restored.reverse = savedSettings[index].reverse;
            restored.normalize = savedSettings[index].normalize;
            restored.tuneSemitones = savedSettings[index].tuneSemitones;
            restored.tuneCents = savedSettings[index].tuneCents;
            setSampleSettings(channel, restored);
        }
    }
}


juce::AudioProcessorEditor* FrankensteinAudioProcessor::createEditor()
{
    return new FrankensteinAudioProcessorEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new FrankensteinAudioProcessor();
}

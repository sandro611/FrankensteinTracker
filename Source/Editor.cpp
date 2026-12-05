#include "Editor.h"

namespace
{
const auto background = juce::Colour::fromRGB(14, 17, 21);
const auto panel = juce::Colour::fromRGB(22, 26, 31);
const auto panelRaised = juce::Colour::fromRGB(30, 35, 41);
const auto lineColour = juce::Colour::fromRGB(49, 57, 65);
const auto textColour = juce::Colour::fromRGB(218, 226, 232);
const auto dimText = juce::Colour::fromRGB(124, 137, 148);
const auto accent = juce::Colour::fromRGB(113, 226, 184);
const auto warnColour = juce::Colour::fromRGB(255, 190, 105);
const auto trackColours = std::array<juce::Colour, 8> {
    juce::Colour::fromRGB(113, 226, 184), juce::Colour::fromRGB(114, 193, 255),
    juce::Colour::fromRGB(255, 190, 105), juce::Colour::fromRGB(205, 154, 255),
    juce::Colour::fromRGB(255, 127, 153), juce::Colour::fromRGB(112, 221, 216),
    juce::Colour::fromRGB(255, 214, 117), juce::Colour::fromRGB(169, 190, 255)
};

juce::String parameterId(const juce::String& prefix, int index)
{
    return prefix + juce::String(index + 1);
}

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

juce::StringArray makeLineEffectNames()
{
    return { "Off", "Reverse", "Echo", "Reverb", "Distortion", "Granular", "Time Stretch" };
}

juce::String hexByte(int value)
{
    return juce::String::toHexString(juce::jlimit(0, 255, value)).toUpperCase().paddedLeft('0', 2);
}

juce::String effectCode(int effect)
{
    switch (effect)
    {
        case FrankensteinAudioProcessor::reverseEffect: return "REV";
        case FrankensteinAudioProcessor::echoEffect: return "ECH";
        case FrankensteinAudioProcessor::reverbEffect: return "RVB";
        case FrankensteinAudioProcessor::distortionEffect: return "DST";
        case FrankensteinAudioProcessor::granularEffect: return "GRN";
        case FrankensteinAudioProcessor::timeStretchEffect: return "TMS";
        default: return {};
    }
}

juce::String formatSeconds(int frames, double sampleRate)
{
    if (sampleRate <= 0.0)
        return juce::String(frames) + " fr";
    return juce::String(static_cast<double>(frames) / sampleRate, 3) + " s";
}
}

TrackerGrid::TrackerGrid(FrankensteinAudioProcessor& processorToUse) : processor(processorToUse)
{
    setSize(1000, headerHeight + FrankensteinAudioProcessor::lineCount * rowHeight);

    // The repaint timer is started from parentHierarchyChanged rather than here,
    // so no timer is registered while the host is still constructing the editor.
    lastPaintedLine = processor.getPlayingLine();
}

void TrackerGrid::parentHierarchyChanged()
{
    if (isShowing() && !isTimerRunning())
        startTimerHz(8);
}

void TrackerGrid::updateRepaintTimer()
{
    const auto line = processor.getPlayingLine();
    if (line == lastPaintedLine)
        return;

    lastPaintedLine = line;
    startTimerHz(line >= 0 ? 30 : 8);
}

void TrackerGrid::setNoteInput(int note, int velocity, int slice)
{
    inputNote = juce::jlimit(0, 127, note);
    inputVelocity = juce::jlimit(1, 127, velocity);
    inputSlice = juce::jlimit(0, 31, slice);
}

void TrackerGrid::setEffectInput(int slot, int effect, int amount)
{
    inputEffectSlot = juce::jlimit(0, FrankensteinAudioProcessor::effectSlots - 1, slot);
    inputEffect = juce::jlimit(FrankensteinAudioProcessor::noEffect, FrankensteinAudioProcessor::timeStretchEffect, effect);
    inputEffectAmount = juce::jlimit(0, 127, amount);
}

void TrackerGrid::setEffectParams(int slot, const std::array<int, FrankensteinAudioProcessor::effectParamCount - 1>& params)
{
    juce::ignoreUnused(slot);
    inputEffectParams = params;
}

void TrackerGrid::applyEffectToSelectedLine()
{
    auto cell = processor.getCell(processor.getCurrentPattern(), selectedTrack, selectedLine);
    auto& slot = cell.effects[static_cast<size_t>(inputEffectSlot)];
    slot.effect = inputEffect;
    slot.amount = inputEffectAmount;
    slot.params = inputEffectParams;
    processor.setCell(processor.getCurrentPattern(), selectedTrack, selectedLine, cell);
    repaint();
    if (onCellSelected)
        onCellSelected(selectedLine, selectedTrack);
}

bool TrackerGrid::applyEffectSlotToSelectedLine(int slot)
{
    slot = juce::jlimit(0, FrankensteinAudioProcessor::effectSlots - 1, slot);
    if (selectedLine < 0 || selectedTrack < 0)
        return false;

    auto cell = processor.getCell(processor.getCurrentPattern(), selectedTrack, selectedLine);
    auto& effectSlot = cell.effects[static_cast<size_t>(slot)];

    // Pressing the same key again on a line that already carries this effect
    // clears it, so the hotkey toggles the command on and off.
    if (effectSlot.effect == inputEffect && inputEffect != FrankensteinAudioProcessor::noEffect)
    {
        effectSlot.effect = FrankensteinAudioProcessor::noEffect;
    }
    else
    {
        effectSlot.effect = inputEffect;
        effectSlot.amount = inputEffectAmount;
        effectSlot.params = inputEffectParams;
    }

    processor.setCell(processor.getCurrentPattern(), selectedTrack, selectedLine, cell);
    repaint();
    if (onCellSelected)
        onCellSelected(selectedLine, selectedTrack);
    return true;
}

void TrackerGrid::setSelectedTrack(int track)
{
    selectTrack(juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, track));
}

void TrackerGrid::setSelectedLine(int line)
{
    selectedLine = juce::jlimit(0, processor.getPatternLength() - 1, line);
    repaint();
}

void TrackerGrid::selectTrack(int track)
{
    if (selectedTrack == track)
        return;
    selectedTrack = track;
    repaint();
    if (onTrackSelected)
        onTrackSelected(selectedTrack);
}

juce::String TrackerGrid::noteName(int note) const
{
    return juce::MidiMessage::getMidiNoteName(note, true, true, 3);
}

bool TrackerGrid::hitTestCell(juce::Point<int> position, int& line, int& track) const
{
    if (position.y < headerHeight)
        return false;

    line = (position.y - headerHeight) / rowHeight;
    if (line < 0 || line >= processor.getPatternLength())
        return false;

    if (position.x < lineNumberWidth)
    {
        track = -1;
        return true;
    }

    const auto trackWidth = static_cast<float>(getWidth() - lineNumberWidth)
                          / static_cast<float>(FrankensteinAudioProcessor::channelCount);
    track = static_cast<int>(static_cast<float>(position.x - lineNumberWidth) / trackWidth);
    if (track < 0 || track >= FrankensteinAudioProcessor::channelCount)
    {
        track = -1;
        return true;
    }
    return true;
}

void TrackerGrid::paint(juce::Graphics& g)
{
    updateRepaintTimer();

    const auto bounds = getLocalBounds();
    const auto trackWidth = static_cast<float>(juce::jmax(1, getWidth() - lineNumberWidth))
                          / static_cast<float>(FrankensteinAudioProcessor::channelCount);

    g.fillAll(background);
    g.setColour(panel);
    g.fillRect(0, 0, getWidth(), headerHeight);
    g.setColour(lineColour);
    g.drawHorizontalLine(headerHeight - 1, 0.0f, static_cast<float>(getWidth()));

    g.setColour(dimText);
    g.setFont(juce::Font(10.0f, juce::Font::bold));
    g.drawText("LINE", 8, 0, lineNumberWidth - 12, headerHeight, juce::Justification::centredLeft);

    for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
    {
        const auto x = static_cast<float>(lineNumberWidth) + trackWidth * static_cast<float>(track);
        const auto trackIndex = static_cast<size_t>(track);
        const auto sample = processor.getSampleView(track);
        auto title = sample.name.isNotEmpty() ? sample.name : "EMPTY";
        title = juce::String(track + 1).paddedLeft('0', 2) + "  " + title;
        if (sample.settings.reverse)
            title = title + "  [REV]";
        g.setColour(track == selectedTrack ? trackColours[trackIndex] : dimText);
        g.setFont(juce::Font(10.0f, juce::Font::bold));
        g.drawText(title, static_cast<int>(x + 5.0f), 0, juce::jmax(1, static_cast<int>(trackWidth - 10.0f)),
                   headerHeight, juce::Justification::centredLeft, true);
        g.setColour(track == selectedTrack ? trackColours[trackIndex].withAlpha(0.8f) : lineColour);
        g.drawVerticalLine(static_cast<int>(x), 0.0f, static_cast<float>(bounds.getBottom()));
    }

    const auto currentPattern = processor.getCurrentPattern();
    const auto patternLength = processor.getPatternLength();
    const auto activeLine = processor.getPlayingLine();

    for (int line = 0; line < FrankensteinAudioProcessor::lineCount; ++line)
    {
        const auto y = headerHeight + line * rowHeight;
        const auto active = line == activeLine;
        const auto selected = line == selectedLine;
        const auto outsidePattern = line >= patternLength;

        if (active)
        {
            g.setColour(accent.withAlpha(0.13f));
            g.fillRect(0, y, getWidth(), rowHeight);
        }
        else if (line % 16 == 0)
        {
            g.setColour(panel.withAlpha(0.72f));
            g.fillRect(0, y, getWidth(), rowHeight);
        }
        else if (line % 4 == 0)
        {
            g.setColour(panel.withAlpha(0.30f));
            g.fillRect(0, y, getWidth(), rowHeight);
        }

        if (selected && !active)
        {
            g.setColour(accent.withAlpha(0.10f));
            g.fillRect(0, y, getWidth(), rowHeight);
        }
        if (selected)
        {
            g.setColour(accent.withAlpha(0.55f));
            g.drawHorizontalLine(y, 0.0f, static_cast<float>(getWidth()));
            g.drawHorizontalLine(y + rowHeight - 1, 0.0f, static_cast<float>(getWidth()));
        }

        g.setColour(outsidePattern ? dimText.withAlpha(0.4f) : dimText);
        g.setFont(juce::Font(10.0f, line % 16 == 0 ? juce::Font::bold : juce::Font::plain));
        g.drawText(juce::String(line + 1).paddedLeft('0', 3), 8, y, lineNumberWidth - 12, rowHeight,
                   juce::Justification::centredLeft);
        g.setColour(lineColour.withAlpha(line % 4 == 3 ? 0.85f : 0.38f));
        g.drawHorizontalLine(y + rowHeight - 1, 0.0f, static_cast<float>(getWidth()));

        if (outsidePattern)
            continue;

        for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
        {
            const auto x = static_cast<float>(lineNumberWidth) + trackWidth * static_cast<float>(track);
            const auto cell = processor.getCell(currentPattern, track, line);

            const auto hasAnyEffect = cell.effects[0].effect != FrankensteinAudioProcessor::noEffect
                                   || cell.effects[1].effect != FrankensteinAudioProcessor::noEffect;
            if (cell.note < 0 && !hasAnyEffect)
                continue;

            const auto cellBounds = juce::Rectangle<float>(x + 4.0f, static_cast<float>(y + 3), trackWidth - 8.0f,
                                                            static_cast<float>(rowHeight - 6));
            g.setColour(trackColours[static_cast<size_t>(track)].withAlpha(hasAnyEffect ? 0.22f : 0.14f));
            g.fillRoundedRectangle(cellBounds, 3.0f);
            g.setColour(trackColours[static_cast<size_t>(track)]);
            g.setFont(juce::Font(10.0f, juce::Font::bold));

            const auto value = cell.note < 0 ? juce::String("---")
                                             : noteName(cell.note) + " " + juce::String(cell.slice + 1).paddedLeft('0', 2)
                                                   + " " + hexByte(cell.velocity);
            auto textBounds = cellBounds.toNearestInt().reduced(4, 0);
            const auto effectCount = (cell.effects[0].effect != FrankensteinAudioProcessor::noEffect ? 1 : 0)
                                   + (cell.effects[1].effect != FrankensteinAudioProcessor::noEffect ? 1 : 0);
            if (effectCount > 0)
                textBounds.setRight(textBounds.getRight() - (effectCount == 2 ? 74 : 43));
            g.drawText(value, textBounds, juce::Justification::centredLeft, true);

            auto effectBounds = cellBounds.toNearestInt().reduced(2, 0);
            auto effectX = effectBounds.getRight();
            for (int slot = FrankensteinAudioProcessor::effectSlots - 1; slot >= 0; --slot)
            {
                const auto& effectSlot = cell.effects[static_cast<size_t>(slot)];
                if (effectSlot.effect == FrankensteinAudioProcessor::noEffect)
                    continue;

                g.setFont(juce::Font(8.0f, juce::Font::bold));
                g.setColour(trackColours[static_cast<size_t>(track)].withAlpha(slot == 0 ? 1.0f : 0.75f));
                effectX -= 38;
                g.drawText(effectCode(effectSlot.effect) + " " + juce::String(effectSlot.amount).paddedLeft('0', 2),
                           juce::Rectangle<int>(effectX, effectBounds.getY(), 38, effectBounds.getHeight()),
                           juce::Justification::centredRight, true);
                effectX -= 2;
            }
        }
    }
}

void TrackerGrid::mouseDown(const juce::MouseEvent& event)
{
    int line = 0;
    int track = -1;
    if (!hitTestCell(event.getPosition(), line, track))
    {
        if (event.y < headerHeight && event.x >= lineNumberWidth)
        {
            const auto trackWidth = static_cast<float>(getWidth() - lineNumberWidth)
                                  / static_cast<float>(FrankensteinAudioProcessor::channelCount);
            const auto headerTrack = static_cast<int>(static_cast<float>(event.x - lineNumberWidth) / trackWidth);
            if (headerTrack >= 0 && headerTrack < FrankensteinAudioProcessor::channelCount)
                selectTrack(headerTrack);
        }
        return;
    }

    // A single click only highlights: the line across the grid, the track where
    // the click landed. Nothing is written until a double click or a hotkey.
    selectedLine = line;
    if (track >= 0)
        selectTrack(track);

    repaint();
    if (onCellSelected)
        onCellSelected(selectedLine, selectedTrack);
}

void TrackerGrid::mouseDoubleClick(const juce::MouseEvent& event)
{
    int line = 0;
    int track = -1;
    if (!hitTestCell(event.getPosition(), line, track) || track < 0)
        return;

    selectedLine = line;
    selectTrack(track);

    auto cell = processor.getCell(processor.getCurrentPattern(), track, line);
    if (event.mods.isRightButtonDown() || event.mods.isAltDown())
    {
        cell = {};
    }
    else if (cell.note >= 0)
    {
        cell.note = -1;
    }
    else
    {
        cell.note = inputNote;
        cell.velocity = inputVelocity;
        cell.slice = juce::jlimit(0, processor.getSliceCount(track) - 1, inputSlice);
    }

    processor.setCell(processor.getCurrentPattern(), track, line, cell);
    repaint();
    if (onCellSelected)
        onCellSelected(selectedLine, selectedTrack);
}

void TrackerGrid::mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    int line = 0;
    int track = -1;
    if (!hitTestCell(event.getPosition(), line, track) || track < 0)
        return;

    selectTrack(track);
    selectedLine = line;
    auto cell = processor.getCell(processor.getCurrentPattern(), track, line);
    const auto direction = wheel.deltaY > 0.0f ? 1 : -1;
    if (cell.note >= 0)
    {
        if (event.mods.isShiftDown())
            cell.note = juce::jlimit(0, 127, cell.note + direction);
        else
            cell.slice = (cell.slice + direction + processor.getSliceCount(track)) % processor.getSliceCount(track);
        processor.setCell(processor.getCurrentPattern(), track, line, cell);
    }
    else if (event.mods.isShiftDown())
    {
        inputNote = juce::jlimit(0, 127, inputNote + direction);
    }
    repaint();
    if (onCellSelected)
        onCellSelected(selectedLine, selectedTrack);
}

void TrackerGrid::timerCallback()
{
    const auto line = processor.getPlayingLine();
    if (line != lastPaintedLine)
        repaint();
}

SampleWaveformView::SampleWaveformView(FrankensteinAudioProcessor& processorToUse) : processor(processorToUse)
{
}

void SampleWaveformView::parentHierarchyChanged()
{
    if (isShowing() && !isTimerRunning())
        startTimerHz(4);
}

void SampleWaveformView::setTrack(int trackToUse)
{
    track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, trackToUse);
    repaint();
}

void SampleWaveformView::refreshSampleBounds()
{
    const auto sample = processor.getSampleView(track);
    sampleFrames = sample.buffer != nullptr ? sample.buffer->getNumSamples() : 0;
    if (sampleFrames > 0)
    {
        regionStartFraction = static_cast<float>(sample.settings.startFrame) / static_cast<float>(sampleFrames);
        const auto endFrame = sample.settings.endFrame > 0 ? sample.settings.endFrame : sampleFrames;
        regionEndFraction = static_cast<float>(endFrame) / static_cast<float>(sampleFrames);
    }
    else
    {
        regionStartFraction = 0.0f;
        regionEndFraction = 1.0f;
    }
}

bool SampleWaveformView::hitTestMarker(juce::Point<int> position, int& markerIndex) const
{
    markerIndex = -1;
    if (sampleFrames <= 0 || inner.getWidth() <= 1.0f)
        return false;

    const auto settings = processor.getSampleSettings(track);
    const auto markerCount = settings.slicePointCount > 1 ? settings.slicePointCount : 2;

    auto bestDistance = 8.0f;
    for (int i = 0; i < markerCount; ++i)
    {
        const auto fraction = settings.slicePoints[static_cast<size_t>(i)];
        const auto x = inner.getX() + (regionStartFraction + fraction * (regionEndFraction - regionStartFraction)) * inner.getWidth();
        const auto distance = std::abs(static_cast<float>(position.x) - x);
        if (distance < bestDistance)
        {
            bestDistance = distance;
            markerIndex = i;
        }
    }

    return markerIndex >= 0;
}

void SampleWaveformView::applyMarkerDrag(int markerIndex, float fraction)
{
    auto settings = processor.getSampleSettings(track);
    if (sampleFrames <= 0 || settings.slicePointCount < 2)
        return;

    fraction = juce::jlimit(0.0f, 1.0f, fraction);

    if (markerIndex == 0)
    {
        const auto frame = juce::roundToInt(fraction * static_cast<float>(sampleFrames));
        const auto endFrame = settings.endFrame > 0 ? settings.endFrame : sampleFrames;
        settings.startFrame = juce::jlimit(0, juce::jmax(0, endFrame - 1), frame);
        settings.endFrame = endFrame;
    }
    else if (markerIndex == settings.slicePointCount - 1)
    {
        const auto frame = juce::roundToInt(fraction * static_cast<float>(sampleFrames));
        settings.endFrame = juce::jlimit(settings.startFrame + 1, sampleFrames, frame);
    }
    else
    {
        processor.setSlicePoint(track, markerIndex, fraction);
        repaint();
        if (onEdit)
            onEdit();
        return;
    }

    processor.setSampleSettings(track, settings);
    repaint();
    if (onEdit)
        onEdit();
}

void SampleWaveformView::mouseDown(const juce::MouseEvent& event)
{
    int marker = -1;
    if (hitTestMarker(event.getPosition(), marker))
    {
        draggingMarker = marker;
        return;
    }

    // Clicking empty waveform space jumps the nearest marker to the click.
    if (sampleFrames > 0 && inner.contains(event.getPosition().toFloat()))
    {
        const auto fraction = juce::jlimit(0.0f, 1.0f,
                                          (static_cast<float>(event.x) - inner.getX()) / juce::jmax(1.0f, inner.getWidth()));
        const auto regionFraction = juce::jlimit(0.0f, 1.0f,
                                                (fraction - regionStartFraction) / juce::jmax(0.0001f, regionEndFraction - regionStartFraction));

        auto nearest = -1;
        auto bestDistance = 1.0f;
        const auto settings = processor.getSampleSettings(track);
        for (int i = 0; i < settings.slicePointCount; ++i)
        {
            const auto distance = std::abs(settings.slicePoints[static_cast<size_t>(i)] - regionFraction);
            if (distance < bestDistance)
            {
                bestDistance = distance;
                nearest = i;
            }
        }
        if (nearest >= 0)
            applyMarkerDrag(nearest, regionFraction);
    }
}

void SampleWaveformView::mouseDrag(const juce::MouseEvent& event)
{
    if (draggingMarker < 0 || sampleFrames <= 0)
        return;

    const auto clamped = juce::jlimit(static_cast<int>(inner.getX()), static_cast<int>(inner.getRight()), event.x);
    const auto fraction = (static_cast<float>(clamped) - inner.getX()) / juce::jmax(1.0f, inner.getWidth());
    const auto regionFraction = juce::jlimit(0.0f, 1.0f,
                                            (fraction - regionStartFraction) / juce::jmax(0.0001f, regionEndFraction - regionStartFraction));
    applyMarkerDrag(draggingMarker, regionFraction);
}

void SampleWaveformView::mouseUp(const juce::MouseEvent&)
{
    draggingMarker = -1;
}

void SampleWaveformView::mouseMove(const juce::MouseEvent& event)
{
    int marker = -1;
    const auto hovering = hitTestMarker(event.getPosition(), marker);
    if (hovering != (hoverMarker >= 0) || marker != hoverMarker)
    {
        hoverMarker = hovering ? marker : -1;
        setMouseCursor(hovering ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void SampleWaveformView::mouseDoubleClick(const juce::MouseEvent&)
{
    processor.setSliceCount(track, processor.getSliceCount(track));
    repaint();
    if (onEdit)
        onEdit();
}

void SampleWaveformView::paint(juce::Graphics& g)
{
    refreshSampleBounds();

    auto bounds = getLocalBounds().toFloat();
    g.setColour(panel);
    g.fillRoundedRectangle(bounds, 6.0f);
    g.setColour(lineColour);
    g.drawRoundedRectangle(bounds.reduced(0.5f), 6.0f, 1.0f);

    const auto sample = processor.getSampleView(track);
    if (sample.buffer == nullptr || sample.buffer->getNumSamples() <= 1)
    {
        g.setColour(dimText);
        g.setFont(juce::Font(10.0f));
        g.drawText("Load a WAV, AIFF, FLAC or OGG sample to edit it here", getLocalBounds().reduced(8),
                   juce::Justification::centredLeft);
        return;
    }

    inner = bounds.reduced(8.0f, 7.0f);
    const auto centerY = inner.getCentreY();
    const auto halfHeight = inner.getHeight() * 0.40f;
    const auto sampleCount = sample.buffer->getNumSamples();
    const auto width = juce::jmax(1, static_cast<int>(inner.getWidth()));
    const auto& settings = sample.settings;

    const auto regionX = inner.getX() + regionStartFraction * inner.getWidth();
    const auto regionRight = inner.getX() + regionEndFraction * inner.getWidth();
    g.setColour(background.withAlpha(0.55f));
    g.fillRect(inner.getX(), inner.getY(), juce::jmax(0.0f, regionX - inner.getX()), inner.getHeight());
    g.fillRect(regionRight, inner.getY(), juce::jmax(0.0f, inner.getRight() - regionRight), inner.getHeight());

    g.setColour(lineColour.withAlpha(0.75f));
    g.drawHorizontalLine(static_cast<int>(centerY), inner.getX(), inner.getRight());
    g.setColour(trackColours[static_cast<size_t>(track)]);
    for (int x = 0; x < width; ++x)
    {
        const auto start = x * sampleCount / width;
        const auto end = juce::jmax(start + 1, (x + 1) * sampleCount / width);
        auto minimum = 1.0f;
        auto maximum = -1.0f;
        for (auto index = start; index < juce::jmin(sampleCount, end); ++index)
        {
            const auto value = sample.buffer->getSample(0, index);
            minimum = juce::jmin(minimum, value);
            maximum = juce::jmax(maximum, value);
        }
        const auto px = inner.getX() + static_cast<float>(x);
        g.drawLine(px, centerY - maximum * halfHeight, px, centerY - minimum * halfHeight, 1.0f);
    }

    if (settings.fadeInFrames > 0.0f || settings.fadeOutFrames > 0.0f)
    {
        const auto framesPerPixel = static_cast<float>(sampleCount) / juce::jmax(1.0f, inner.getWidth());
        g.setColour(warnColour.withAlpha(0.8f));
        if (settings.fadeInFrames > 0.0f)
        {
            const auto fadeWidth = settings.fadeInFrames / framesPerPixel;
            juce::Path fadeIn;
            fadeIn.startNewSubPath(regionX, inner.getBottom());
            fadeIn.lineTo(regionX + fadeWidth, inner.getY());
            g.strokePath(fadeIn, juce::PathStrokeType(1.2f));
        }
        if (settings.fadeOutFrames > 0.0f)
        {
            const auto fadeWidth = settings.fadeOutFrames / framesPerPixel;
            juce::Path fadeOut;
            fadeOut.startNewSubPath(regionRight - fadeWidth, inner.getY());
            fadeOut.lineTo(regionRight, inner.getBottom());
            g.strokePath(fadeOut, juce::PathStrokeType(1.2f));
        }
    }

    for (int i = 0; i < settings.slicePointCount; ++i)
    {
        const auto fraction = settings.slicePoints[static_cast<size_t>(i)];
        const auto x = inner.getX() + (regionStartFraction + fraction * (regionEndFraction - regionStartFraction)) * inner.getWidth();
        const auto isTrimHandle = i == 0 || i == settings.slicePointCount - 1;
        const auto isHovered = i == hoverMarker || i == draggingMarker;

        g.setColour(isTrimHandle ? warnColour : accent.withAlpha(0.7f));
        g.drawVerticalLine(static_cast<int>(x), inner.getY(), inner.getBottom());

        if (isTrimHandle || isHovered)
        {
            g.setColour(isTrimHandle ? warnColour : accent);
            g.fillRect(x - 1.5f, inner.getY() - 4.0f, 3.0f, 8.0f);
            g.fillRect(x - 1.5f, inner.getBottom() - 4.0f, 3.0f, 8.0f);
        }
    }

    const auto regionFrames = juce::jmax(0, (settings.endFrame > 0 ? settings.endFrame : sampleCount) - settings.startFrame);
    g.setColour(dimText);
    g.setFont(juce::Font(9.0f));
    g.drawText("TRIM", static_cast<int>(regionX + 3.0f), static_cast<int>(inner.getY()) + 1, 40, 12,
               juce::Justification::centredLeft);
    g.drawText(formatSeconds(regionFrames, sample.sampleRate), getLocalBounds().reduced(8),
               juce::Justification::bottomRight);
}

void SampleWaveformView::timerCallback()
{
    if (draggingMarker >= 0)
        return;

    const auto sample = processor.getSampleView(track);
    const auto frames = sample.buffer != nullptr ? sample.buffer->getNumSamples() : 0;
    if (frames != sampleFrames)
    {
        repaint();
        return;
    }
    if (frames > 0)
    {
        const auto endFrame = sample.settings.endFrame > 0 ? sample.settings.endFrame : frames;
        const auto startFraction = static_cast<float>(sample.settings.startFrame) / static_cast<float>(frames);
        const auto endFraction = static_cast<float>(endFrame) / static_cast<float>(frames);
        if (startFraction != regionStartFraction || endFraction != regionEndFraction)
            repaint();
    }
}

FrankensteinAudioProcessorEditor::FrankensteinAudioProcessorEditor(FrankensteinAudioProcessor& processorToUse)
    : AudioProcessorEditor(&processorToUse), processor(processorToUse), grid(processorToUse), waveform(processorToUse)
{
    setSize(1180, 1000);
    setResizable(true, true);
    setResizeLimits(760, 620, 1900, 1300);

    brandLabel.setText("FRANKENSTEIN TRACKER", juce::dontSendNotification);
    brandLabel.setFont(juce::Font(22.0f, juce::Font::bold));
    brandLabel.setColour(juce::Label::textColourId, textColour);
    addAndMakeVisible(brandLabel);
    subtitleLabel.setText("SAMPLE TRACKER  ·  8 TRACKS  ·  VERTICAL PATTERNS", juce::dontSendNotification);
    subtitleLabel.setFont(juce::Font(10.0f, juce::Font::bold));
    subtitleLabel.setColour(juce::Label::textColourId, dimText);
    addAndMakeVisible(subtitleLabel);

    auto setupLabel = [this](juce::Label& label, const juce::String& value)
    {
        label.setText(value, juce::dontSendNotification);
        label.setFont(juce::Font(9.0f, juce::Font::bold));
        label.setColour(juce::Label::textColourId, dimText);
        addAndMakeVisible(label);
    };
    setupLabel(patternLabel, "PATTERN");
    setupLabel(clipLabel, "CLIP LAUNCHER");
    setupLabel(lengthLabel, "LINES");
    setupLabel(effectLabel, "FX SLOT 1");
    setupLabel(effectAmountLabel, "AMOUNT 64");
    setupLabel(effectLabel2, "FX SLOT 2");
    setupLabel(effectAmountLabel2, "AMOUNT 64");
    setupLabel(selectedCellLabel, "LINE 001  /  TRACK 01");
    setupLabel(trackLabel, "SAMPLE TRACK");
    setupLabel(sliceLabel, "SLICE COUNT");
    setupLabel(noteLabel, "NOTE INPUT");
    setupLabel(velocityLabel, "VELOCITY");
    setupLabel(tempoLabel, "TEMPO");
    setupLabel(masterLabel, "MASTER");
    setupLabel(sampleNameLabel, "No sample loaded");
    setupLabel(editSectionLabel, "SAMPLE EDIT  —  DRAG ORANGE HANDLES TO TRIM, GREEN LINES TO SLICE");
    setupLabel(trimStartLabel, "TRIM IN");
    setupLabel(trimEndLabel, "TRIM OUT");
    setupLabel(fadeInLabel, "FADE IN");
    setupLabel(fadeOutLabel, "FADE OUT");
    setupLabel(gainLabel, "GAIN");
    setupLabel(tuneLabel, "TUNE");
    setupLabel(hotkeyLabel, "HOTKEYS   1-7: slot 1 effect    SHIFT + 1-7: slot 2 effect    ENTER: write the picked slot to the highlighted line");
    setupLabel(footerLabel, "CLICK: highlight line    DOUBLE CLICK: write / clear note    WHEEL: slice    SHIFT + WHEEL: transpose    RIGHT CLICK: clear cell");

    runButton.setClickingTogglesState(true);
    runButton.setColour(juce::TextButton::buttonColourId, panelRaised);
    runButton.setColour(juce::TextButton::buttonOnColourId, accent.darker(0.55f));
    runButton.setColour(juce::TextButton::textColourOffId, textColour);
    runButton.setColour(juce::TextButton::textColourOnId, accent);
    addAndMakeVisible(runButton);

    hostSyncButton.setColour(juce::ToggleButton::textColourId, textColour);
    hostSyncButton.setColour(juce::ToggleButton::tickColourId, accent);
    addAndMakeVisible(hostSyncButton);

    patternBox.addItemList(makePatternNames(), 1);
    lengthBox.addItemList(makeLengthNames(), 1);
    styleCombo(patternBox);
    styleCombo(lengthBox);
    addAndMakeVisible(patternBox);
    addAndMakeVisible(lengthBox);

    for (int pattern = 0; pattern < FrankensteinAudioProcessor::patternCount; ++pattern)
    {
        auto& clip = clipButtons[static_cast<size_t>(pattern)];
        clip.setButtonText(juce::String(pattern + 1).paddedLeft('0', 2));
        clip.setTooltip("Launch Clip " + juce::String(pattern + 1) + " / Pattern " + juce::String(pattern + 1));
        clip.setClickingTogglesState(true);
        clip.setColour(juce::TextButton::buttonColourId, panelRaised);
        clip.setColour(juce::TextButton::buttonOnColourId, accent.darker(0.55f));
        clip.setColour(juce::TextButton::textColourOffId, textColour);
        clip.setColour(juce::TextButton::textColourOnId, accent);
        addAndMakeVisible(clip);
        clip.onClick = [this, pattern] { patternBox.setSelectedId(pattern + 1, juce::sendNotification); };
    }

    for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
    {
        const auto index = static_cast<size_t>(track);
        const auto trackName = "TRACK " + juce::String(track + 1).paddedLeft('0', 2);
        trackLabels[index].setText(trackName, juce::dontSendNotification);
        trackLabels[index].setFont(juce::Font(9.0f, juce::Font::bold));
        trackLabels[index].setColour(juce::Label::textColourId, trackColours[index]);
        addAndMakeVisible(trackLabels[index]);

        trackGains[index].setRange(0.0, 1.0, 0.001);
        styleSlider(trackGains[index]);
        addAndMakeVisible(trackGains[index]);

        trackMutes[index].setButtonText("M");
        trackMutes[index].setTooltip("Mute this sample track");
        trackMutes[index].setColour(juce::ToggleButton::textColourId, dimText);
        trackMutes[index].setColour(juce::ToggleButton::tickColourId, accent);
        addAndMakeVisible(trackMutes[index]);
        trackGainAttachments[index] = std::make_unique<SliderAttachment>(processor.parameters, parameterId("volume", track), trackGains[index]);
        trackMuteAttachments[index] = std::make_unique<ButtonAttachment>(processor.parameters, parameterId("mute", track), trackMutes[index]);
    }

    for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
        selectedTrackBox.addItem("Track " + juce::String(track + 1).paddedLeft('0', 2), track + 1);
    styleCombo(selectedTrackBox);
    selectedTrackBox.setSelectedId(1, juce::dontSendNotification);
    addAndMakeVisible(selectedTrackBox);

    for (const auto slices : { 1, 2, 4, 8, 16, 32 })
        sliceBox.addItem(juce::String(slices) + " slices", slices);
    styleCombo(sliceBox);
    sliceBox.setSelectedId(processor.getSliceCount(0), juce::dontSendNotification);
    addAndMakeVisible(sliceBox);

    for (int note = 0; note < 128; ++note)
        noteInputBox.addItem(juce::MidiMessage::getMidiNoteName(note, true, true, 3), note + 1);
    noteInputBox.setSelectedId(61, juce::dontSendNotification);
    styleCombo(noteInputBox);
    addAndMakeVisible(noteInputBox);

    effectSlotBox.addItem("Slot 1", 1);
    effectSlotBox.addItem("Slot 2", 2);
    styleCombo(effectSlotBox);
    effectSlotBox.setSelectedId(1, juce::dontSendNotification);
    effectSlotBox.setTooltip("Which slot WRITE FX TO LINE writes");
    addAndMakeVisible(effectSlotBox);

    lineEffectBox.addItemList(makeLineEffectNames(), 1);
    styleCombo(lineEffectBox);
    lineEffectBox.setSelectedId(1, juce::dontSendNotification);
    addAndMakeVisible(lineEffectBox);

    lineEffectBox2.addItemList(makeLineEffectNames(), 1);
    styleCombo(lineEffectBox2);
    lineEffectBox2.setSelectedId(1, juce::dontSendNotification);
    addAndMakeVisible(lineEffectBox2);

    lineEffectAmountSlider.setRange(0.0, 127.0, 1.0);
    lineEffectAmountSlider.setValue(64.0, juce::dontSendNotification);
    styleSlider(lineEffectAmountSlider);
    addAndMakeVisible(lineEffectAmountSlider);

    lineEffectAmountSlider2.setRange(0.0, 127.0, 1.0);
    lineEffectAmountSlider2.setValue(64.0, juce::dontSendNotification);
    styleSlider(lineEffectAmountSlider2);
    addAndMakeVisible(lineEffectAmountSlider2);

    for (int i = 0; i < FrankensteinAudioProcessor::effectParamCount - 1; ++i)
    {
        const auto index = static_cast<size_t>(i);
        effectParamSliders[index].setRange(0.0, 127.0, 1.0);
        effectParamSliders[index].setValue(64.0, juce::dontSendNotification);
        styleSlider(effectParamSliders[index]);
        addAndMakeVisible(effectParamSliders[index]);

        effectParamSliders2[index].setRange(0.0, 127.0, 1.0);
        effectParamSliders2[index].setValue(64.0, juce::dontSendNotification);
        styleSlider(effectParamSliders2[index]);
        addAndMakeVisible(effectParamSliders2[index]);

        setupLabel(effectParamLabels[index], "P" + juce::String(i + 1));
        setupLabel(effectParamLabels2[index], "P" + juce::String(i + 1));
    }

    velocitySlider.setRange(1.0, 127.0, 1.0);
    velocitySlider.setValue(100.0, juce::dontSendNotification);
    styleSlider(velocitySlider);
    addAndMakeVisible(velocitySlider);

    tempoSlider.setRange(40.0, 240.0, 0.1);
    tempoSlider.setValue(120.0, juce::dontSendNotification);
    styleSlider(tempoSlider, " BPM");
    addAndMakeVisible(tempoSlider);

    masterSlider.setRange(0.0, 1.0, 0.001);
    masterSlider.setValue(0.8, juce::dontSendNotification);
    styleSlider(masterSlider);
    addAndMakeVisible(masterSlider);

    for (auto* slider : { &trimStartSlider, &trimEndSlider, &fadeInSlider, &fadeOutSlider })
    {
        slider->setRange(0.0, 1.0, 0.0001);
        styleSlider(*slider);
        addAndMakeVisible(*slider);
    }
    gainSlider.setRange(0.0, 4.0, 0.01);
    gainSlider.setValue(1.0, juce::dontSendNotification);
    styleSlider(gainSlider, " x");
    addAndMakeVisible(gainSlider);

    tuneSemiSlider.setRange(-24.0, 24.0, 1.0);
    tuneSemiSlider.setValue(0.0, juce::dontSendNotification);
    styleSlider(tuneSemiSlider);
    addAndMakeVisible(tuneSemiSlider);

    tuneCentsSlider.setRange(-100.0, 100.0, 1.0);
    tuneCentsSlider.setValue(0.0, juce::dontSendNotification);
    styleSlider(tuneCentsSlider);
    addAndMakeVisible(tuneCentsSlider);

    for (auto* button : { &normalizeButton, &reverseSampleButton, &clearTrimButton })
    {
        button->setColour(juce::TextButton::buttonColourId, panelRaised);
        button->setColour(juce::TextButton::textColourOffId, textColour);
        addAndMakeVisible(*button);
    }
    normalizeButton.setTooltip("Scale the sample so its loudest peak sits at full scale");
    reverseSampleButton.setTooltip("Flip the whole sample end to end");
    clearTrimButton.setTooltip("Reset trim and fades back to the whole file");

    loopButton.setColour(juce::ToggleButton::textColourId, textColour);
    loopButton.setColour(juce::ToggleButton::tickColourId, accent);
    loopButton.setTooltip("When off, a slice plays once and stops instead of sustaining");
    addAndMakeVisible(loopButton);

    for (auto* button : { &loadSampleButton, &chopButton, &clearButton, &writeEffectButton })
    {
        button->setColour(juce::TextButton::buttonColourId, panelRaised);
        button->setColour(juce::TextButton::textColourOffId, textColour);
        addAndMakeVisible(*button);
    }
    chopButton.setTooltip("Redistribute the slice markers evenly across the trimmed region");
    writeEffectButton.setTooltip("Write the selected slot's effect, amount and shape to the highlighted line");

    trackerViewport.setViewedComponent(&grid, false);
    trackerViewport.setScrollBarsShown(true, false);
    trackerViewport.setScrollOnDragEnabled(false);
    addAndMakeVisible(trackerViewport);
    addAndMakeVisible(waveform);

    patternAttachment = std::make_unique<ComboAttachment>(processor.parameters, "pattern", patternBox);
    lengthAttachment = std::make_unique<ComboAttachment>(processor.parameters, "length", lengthBox);
    runAttachment = std::make_unique<ButtonAttachment>(processor.parameters, "run", runButton);
    syncAttachment = std::make_unique<ButtonAttachment>(processor.parameters, "hostSync", hostSyncButton);
    tempoAttachment = std::make_unique<SliderAttachment>(processor.parameters, "tempo", tempoSlider);
    masterAttachment = std::make_unique<SliderAttachment>(processor.parameters, "master", masterSlider);

    setWantsKeyboardFocus(true);

    const auto updateNoteInput = [this]
    {
        grid.setNoteInput(noteInputBox.getSelectedId() - 1, static_cast<int>(velocitySlider.getValue()), sliceBox.getSelectedId() - 1);
    };
    const auto updateEffectInput = [this]
    {
        const auto amount = static_cast<int>(lineEffectAmountSlider.getValue());
        effectAmountLabel.setText("AMOUNT " + juce::String(amount).paddedLeft('0', 2), juce::dontSendNotification);
        commitEffectSlot(0);
    };
    const auto updateEffectInput2 = [this]
    {
        const auto amount = static_cast<int>(lineEffectAmountSlider2.getValue());
        effectAmountLabel2.setText("AMOUNT " + juce::String(amount).paddedLeft('0', 2), juce::dontSendNotification);
        commitEffectSlot(1);
    };

    noteInputBox.onChange = updateNoteInput;
    velocitySlider.onValueChange = updateNoteInput;
    lineEffectBox.onChange = [this] { commitEffectSlot(0); };
    lineEffectAmountSlider.onValueChange = updateEffectInput;
    lineEffectBox2.onChange = [this] { commitEffectSlot(1); };
    lineEffectAmountSlider2.onValueChange = updateEffectInput2;

    for (int i = 0; i < FrankensteinAudioProcessor::effectParamCount - 1; ++i)
    {
        const auto index = static_cast<size_t>(i);
        effectParamSliders[index].onValueChange = [this] { commitEffectSlot(0); };
        effectParamSliders2[index].onValueChange = [this] { commitEffectSlot(1); };
    }

    trimStartSlider.onValueChange = [this]
    {
        if (updatingFromModel)
            return;
        const auto track = selectedTrackBox.getSelectedId() - 1;
        const auto sample = processor.getSampleView(track);
        if (sample.buffer == nullptr)
            return;
        auto settings = sample.settings;
        const auto frames = sample.buffer->getNumSamples();
        const auto endFrame = settings.endFrame > 0 ? settings.endFrame : frames;
        settings.endFrame = endFrame;
        settings.startFrame = juce::jlimit(0, juce::jmax(0, endFrame - 1),
                                          juce::roundToInt(trimStartSlider.getValue() * static_cast<double>(frames)));
        processor.setSampleSettings(track, settings);
        commitSampleSettings();
    };
    trimEndSlider.onValueChange = [this]
    {
        if (updatingFromModel)
            return;
        const auto track = selectedTrackBox.getSelectedId() - 1;
        const auto sample = processor.getSampleView(track);
        if (sample.buffer == nullptr)
            return;
        auto settings = sample.settings;
        const auto frames = sample.buffer->getNumSamples();
        settings.endFrame = juce::jlimit(settings.startFrame + 1, frames,
                                        juce::roundToInt(trimEndSlider.getValue() * static_cast<double>(frames)));
        processor.setSampleSettings(track, settings);
        commitSampleSettings();
    };
    fadeInSlider.onValueChange = [this]
    {
        if (updatingFromModel)
            return;
        const auto track = selectedTrackBox.getSelectedId() - 1;
        auto settings = processor.getSampleSettings(track);
        const auto region = static_cast<float>(juce::jmax(1, settings.endFrame - settings.startFrame));
        settings.fadeInFrames = static_cast<float>(fadeInSlider.getValue()) * region;
        processor.setSampleSettings(track, settings);
        commitSampleSettings();
    };
    fadeOutSlider.onValueChange = [this]
    {
        if (updatingFromModel)
            return;
        const auto track = selectedTrackBox.getSelectedId() - 1;
        auto settings = processor.getSampleSettings(track);
        const auto region = static_cast<float>(juce::jmax(1, settings.endFrame - settings.startFrame));
        settings.fadeOutFrames = static_cast<float>(fadeOutSlider.getValue()) * region;
        processor.setSampleSettings(track, settings);
        commitSampleSettings();
    };
    gainSlider.onValueChange = [this]
    {
        if (updatingFromModel)
            return;
        const auto track = selectedTrackBox.getSelectedId() - 1;
        auto settings = processor.getSampleSettings(track);
        settings.gain = static_cast<float>(gainSlider.getValue());
        processor.setSampleSettings(track, settings);
        commitSampleSettings();
    };
    tuneSemiSlider.onValueChange = [this]
    {
        if (updatingFromModel)
            return;
        const auto track = selectedTrackBox.getSelectedId() - 1;
        auto settings = processor.getSampleSettings(track);
        settings.tuneSemitones = static_cast<int>(tuneSemiSlider.getValue());
        processor.setSampleSettings(track, settings);
        commitSampleSettings();
    };
    tuneCentsSlider.onValueChange = [this]
    {
        if (updatingFromModel)
            return;
        const auto track = selectedTrackBox.getSelectedId() - 1;
        auto settings = processor.getSampleSettings(track);
        settings.tuneCents = static_cast<int>(tuneCentsSlider.getValue());
        processor.setSampleSettings(track, settings);
        commitSampleSettings();
    };
    loopButton.onClick = [this]
    {
        if (updatingFromModel)
            return;
        const auto track = selectedTrackBox.getSelectedId() - 1;
        auto settings = processor.getSampleSettings(track);
        settings.loopSlices = loopButton.getToggleState();
        processor.setSampleSettings(track, settings);
        commitSampleSettings();
    };
    normalizeButton.onClick = [this]
    {
        processor.normaliseSample(selectedTrackBox.getSelectedId() - 1);
        commitSampleSettings();
    };
    reverseSampleButton.onClick = [this]
    {
        const auto track = selectedTrackBox.getSelectedId() - 1;
        processor.reverseSample(track);
        processor.setSliceCount(track, processor.getSliceCount(track));
        commitSampleSettings();
    };
    clearTrimButton.onClick = [this]
    {
        processor.clearTrim(selectedTrackBox.getSelectedId() - 1);
        commitSampleSettings();
    };

    waveform.onEdit = [this]
    {
        refreshSampleEditLabels();
        grid.repaint();
    };

    patternBox.onChange = [this]
    {
        grid.repaint();
        refreshClipButtons();
        refreshCellSelection(grid.getSelectedLine(), grid.getSelectedTrack());
    };
    lengthBox.onChange = [this]
    {
        grid.repaint();
        refreshCellSelection(grid.getSelectedLine(), grid.getSelectedTrack());
    };
    selectedTrackBox.onChange = [this]
    {
        const auto track = selectedTrackBox.getSelectedId() - 1;
        grid.setSelectedTrack(track);
        waveform.setTrack(track);
        sliceBox.setSelectedId(processor.getSliceCount(track), juce::dontSendNotification);
        grid.setNoteInput(noteInputBox.getSelectedId() - 1, static_cast<int>(velocitySlider.getValue()), sliceBox.getSelectedId() - 1);
        refreshCellSelection(grid.getSelectedLine(), track);
        refreshSampleControls();
    };
    sliceBox.onChange = [this]
    {
        const auto track = selectedTrackBox.getSelectedId() - 1;
        processor.setSliceCount(track, sliceBox.getSelectedId());
        grid.setNoteInput(noteInputBox.getSelectedId() - 1, static_cast<int>(velocitySlider.getValue()), sliceBox.getSelectedId() - 1);
        grid.repaint();
        waveform.repaint();
        refreshSampleEditLabels();
    };
    effectSlotBox.onChange = [this]
    {
        writeEffectButton.setButtonText(effectSlotBox.getSelectedId() == 2 ? "WRITE FX TO SLOT 2" : "WRITE FX TO SLOT 1");
    };
    grid.onTrackSelected = [this](int track)
    {
        selectedTrackBox.setSelectedId(track + 1, juce::sendNotification);
    };
    grid.onCellSelected = [this](int line, int track) { refreshCellSelection(line, track); };

    loadSampleButton.onClick = [this] { chooseSampleFile(); };
    chopButton.onClick = [this]
    {
        const auto track = selectedTrackBox.getSelectedId() - 1;
        processor.setSliceCount(track, sliceBox.getSelectedId());
        waveform.repaint();
        grid.repaint();
        refreshSampleEditLabels();
    };
    writeEffectButton.onClick = [this] { grid.applyEffectToSelectedLine(); };
    clearButton.onClick = [this]
    {
        processor.clearCurrentPattern();
        grid.repaint();
        refreshCellSelection(grid.getSelectedLine(), grid.getSelectedTrack());
    };

    effectSlotBox.onChange();
    refreshClipButtons();
    refreshCellSelection(grid.getSelectedLine(), grid.getSelectedTrack());
    refreshSampleControls();
    refreshEffectSlotPanel();
}

void FrankensteinAudioProcessorEditor::commitEffectSlot(int slot)
{
    if (updatingFromModel)
        return;

    if (slot == 0)
    {
        grid.setEffectInput(0, lineEffectBox.getSelectedId() - 1, static_cast<int>(lineEffectAmountSlider.getValue()));
        grid.setEffectParams(0, { { static_cast<int>(effectParamSliders[0].getValue()),
                                  static_cast<int>(effectParamSliders[1].getValue()),
                                  static_cast<int>(effectParamSliders[2].getValue()) } });
    }
    else
    {
        grid.setEffectInput(1, lineEffectBox2.getSelectedId() - 1, static_cast<int>(lineEffectAmountSlider2.getValue()));
        grid.setEffectParams(1, { { static_cast<int>(effectParamSliders2[0].getValue()),
                                  static_cast<int>(effectParamSliders2[1].getValue()),
                                  static_cast<int>(effectParamSliders2[2].getValue()) } });
    }
    updateEffectParamLabels(slot);
}

void FrankensteinAudioProcessorEditor::updateEffectParamLabels(int slot)
{
    if (slot == 0)
    {
        const auto effect = lineEffectBox.getSelectedId() - 1;
        for (int i = 0; i < FrankensteinAudioProcessor::effectParamCount - 1; ++i)
            effectParamLabels[static_cast<size_t>(i)].setText(FrankensteinAudioProcessor::effectParameterName(effect, i),
                                                              juce::dontSendNotification);
    }
    else
    {
        const auto effect = lineEffectBox2.getSelectedId() - 1;
        for (int i = 0; i < FrankensteinAudioProcessor::effectParamCount - 1; ++i)
            effectParamLabels2[static_cast<size_t>(i)].setText(FrankensteinAudioProcessor::effectParameterName(effect, i),
                                                               juce::dontSendNotification);
    }
}

void FrankensteinAudioProcessorEditor::refreshEffectSlotPanel()
{
    const auto line = grid.getSelectedLine();
    const auto track = grid.getSelectedTrack();
    const auto cell = processor.getCell(processor.getCurrentPattern(), track, line);

    updatingFromModel = true;
    effectSlotBox.setSelectedId(1, juce::dontSendNotification);
    lineEffectBox.setSelectedId(cell.effects[0].effect + 1, juce::dontSendNotification);
    lineEffectAmountSlider.setValue(cell.effects[0].amount, juce::dontSendNotification);
    lineEffectBox2.setSelectedId(cell.effects[1].effect + 1, juce::dontSendNotification);
    lineEffectAmountSlider2.setValue(cell.effects[1].amount, juce::dontSendNotification);

    for (int i = 0; i < FrankensteinAudioProcessor::effectParamCount - 1; ++i)
    {
        const auto index = static_cast<size_t>(i);
        effectParamSliders[index].setValue(cell.effects[0].params[index], juce::dontSendNotification);
        effectParamSliders2[index].setValue(cell.effects[1].params[index], juce::dontSendNotification);
    }
    updatingFromModel = false;

    updateEffectParamLabels(0);
    updateEffectParamLabels(1);
}

bool FrankensteinAudioProcessorEditor::keyPressed(const juce::KeyPress& key)
{
    const auto code = key.getKeyCode();
    const auto character = key.getTextCharacter();

    // 1..7 choose the effect for slot 1, SHIFT + 1..7 for slot 2, and write the
    // result straight to the highlighted line.
    if (character >= '1' && character <= '7')
    {
        const auto effect = static_cast<int>(character - '1');
        const auto slot = key.getModifiers().isShiftDown() ? 1 : 0;

        if (slot == 0)
        {
            lineEffectBox.setSelectedId(effect + 1, juce::sendNotification);
            commitEffectSlot(0);
            grid.applyEffectSlotToSelectedLine(0);
        }
        else
        {
            lineEffectBox2.setSelectedId(effect + 1, juce::sendNotification);
            commitEffectSlot(1);
            grid.applyEffectSlotToSelectedLine(1);
        }
        return true;
    }

    if (code == juce::KeyPress::returnKey)
    {
        grid.applyEffectSlotToSelectedLine(effectSlotBox.getSelectedId() == 2 ? 1 : 0);
        return true;
    }

    if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)
    {
        const auto slot = effectSlotBox.getSelectedId() == 2 ? 1 : 0;
        auto& box = slot == 0 ? lineEffectBox : lineEffectBox2;
        const auto direction = code == juce::KeyPress::upKey ? 1 : -1;
        const auto next = juce::jlimit(1, FrankensteinAudioProcessor::effectCount, box.getSelectedId() + direction);
        box.setSelectedId(next, juce::sendNotification);
        commitEffectSlot(slot);
        return true;
    }

    return false;
}

bool FrankensteinAudioProcessorEditor::keyStateChanged(bool)
{
    return false;
}

void FrankensteinAudioProcessorEditor::commitSampleSettings()
{
    refreshSampleEditLabels();
    waveform.repaint();
    grid.repaint();
}

void FrankensteinAudioProcessorEditor::refreshSampleEditLabels()
{
    const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
    const auto sample = processor.getSampleView(track);
    const auto& settings = sample.settings;
    const auto frames = sample.buffer != nullptr ? sample.buffer->getNumSamples() : 0;
    const auto endFrame = settings.endFrame > 0 ? settings.endFrame : frames;

    updatingFromModel = true;
    if (frames > 0)
    {
        trimStartSlider.setValue(static_cast<double>(settings.startFrame) / static_cast<double>(frames), juce::dontSendNotification);
        trimEndSlider.setValue(static_cast<double>(endFrame) / static_cast<double>(frames), juce::dontSendNotification);
        const auto region = static_cast<double>(juce::jmax(1, endFrame - settings.startFrame));
        fadeInSlider.setValue(static_cast<double>(settings.fadeInFrames) / region, juce::dontSendNotification);
        fadeOutSlider.setValue(static_cast<double>(settings.fadeOutFrames) / region, juce::dontSendNotification);
    }
    gainSlider.setValue(settings.gain, juce::dontSendNotification);
    tuneSemiSlider.setValue(settings.tuneSemitones, juce::dontSendNotification);
    tuneCentsSlider.setValue(settings.tuneCents, juce::dontSendNotification);
    loopButton.setToggleState(settings.loopSlices, juce::dontSendNotification);
    normalizeButton.setToggleState(settings.normalize, juce::dontSendNotification);
    reverseSampleButton.setToggleState(settings.reverse, juce::dontSendNotification);
    updatingFromModel = false;

    trimStartLabel.setText("TRIM IN  " + formatSeconds(settings.startFrame, sample.sampleRate), juce::dontSendNotification);
    trimEndLabel.setText("TRIM OUT  " + formatSeconds(endFrame, sample.sampleRate), juce::dontSendNotification);
    fadeInLabel.setText("FADE IN  " + formatSeconds(juce::roundToInt(settings.fadeInFrames), sample.sampleRate), juce::dontSendNotification);
    fadeOutLabel.setText("FADE OUT  " + formatSeconds(juce::roundToInt(settings.fadeOutFrames), sample.sampleRate), juce::dontSendNotification);
    gainLabel.setText("GAIN  " + juce::String(settings.gain, 2) + " x", juce::dontSendNotification);
    tuneLabel.setText("TUNE  " + juce::String(settings.tuneSemitones) + " st  " + juce::String(settings.tuneCents) + " c",
                      juce::dontSendNotification);
}

void FrankensteinAudioProcessorEditor::refreshClipButtons()
{
    const auto selectedPattern = juce::jlimit(0, FrankensteinAudioProcessor::patternCount - 1, patternBox.getSelectedId() - 1);
    for (int pattern = 0; pattern < FrankensteinAudioProcessor::patternCount; ++pattern)
        clipButtons[static_cast<size_t>(pattern)].setToggleState(pattern == selectedPattern, juce::dontSendNotification);
}

void FrankensteinAudioProcessorEditor::refreshCellSelection(int line, int track)
{
    line = juce::jlimit(0, processor.getPatternLength() - 1, line);
    track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, track);
    grid.setSelectedLine(line);

    const auto cell = processor.getCell(processor.getCurrentPattern(), track, line);
    selectedCellLabel.setText("LINE " + juce::String(line + 1).paddedLeft('0', 3)
                                   + "  /  TRACK " + juce::String(track + 1).paddedLeft('0', 2),
                               juce::dontSendNotification);

    updatingFromModel = true;
    lineEffectBox.setSelectedId(cell.effects[0].effect + 1, juce::dontSendNotification);
    lineEffectAmountSlider.setValue(cell.effects[0].amount, juce::dontSendNotification);
    effectAmountLabel.setText("AMOUNT " + juce::String(cell.effects[0].amount).paddedLeft('0', 2), juce::dontSendNotification);

    lineEffectBox2.setSelectedId(cell.effects[1].effect + 1, juce::dontSendNotification);
    lineEffectAmountSlider2.setValue(cell.effects[1].amount, juce::dontSendNotification);
    effectAmountLabel2.setText("AMOUNT " + juce::String(cell.effects[1].amount).paddedLeft('0', 2), juce::dontSendNotification);

    for (int i = 0; i < FrankensteinAudioProcessor::effectParamCount - 1; ++i)
    {
        const auto index = static_cast<size_t>(i);
        effectParamSliders[index].setValue(cell.effects[0].params[index], juce::dontSendNotification);
        effectParamSliders2[index].setValue(cell.effects[1].params[index], juce::dontSendNotification);
    }
    updatingFromModel = false;

    updateEffectParamLabels(0);
    updateEffectParamLabels(1);
}

void FrankensteinAudioProcessorEditor::refreshSampleControls()
{
    const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
    const auto sample = processor.getSampleView(track);
    sampleNameLabel.setText(sample.name.isNotEmpty() ? sample.name : "No sample loaded", juce::dontSendNotification);
    sampleNameLabel.setTooltip(processor.getSamplePath(track));
    chopButton.setEnabled(sample.buffer != nullptr);
    const auto hasSample = sample.buffer != nullptr;
    for (auto* control : { static_cast<juce::Component*>(&trimStartSlider), static_cast<juce::Component*>(&trimEndSlider),
                           static_cast<juce::Component*>(&fadeInSlider), static_cast<juce::Component*>(&fadeOutSlider),
                           static_cast<juce::Component*>(&gainSlider), static_cast<juce::Component*>(&tuneSemiSlider),
                           static_cast<juce::Component*>(&tuneCentsSlider), static_cast<juce::Component*>(&normalizeButton),
                           static_cast<juce::Component*>(&reverseSampleButton), static_cast<juce::Component*>(&clearTrimButton),
                           static_cast<juce::Component*>(&loopButton) })
        control->setEnabled(hasSample);

    waveform.setTrack(track);
    waveform.repaint();
    grid.repaint();
    refreshSampleEditLabels();
}

void FrankensteinAudioProcessorEditor::chooseSampleFile()
{
    const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
    fileChooser = std::make_unique<juce::FileChooser>("Load sample into Track " + juce::String(track + 1), juce::File(),
                                                      "*.wav;*.aif;*.aiff;*.flac;*.ogg");
    juce::Component::SafePointer<FrankensteinAudioProcessorEditor> safeThis(this);
    fileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                             [safeThis, track](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        const auto file = chooser.getResult();
        if (!file.existsAsFile())
            return;

        juce::String error;
        if (!safeThis->processor.loadSample(track, file, error))
        {
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Sample could not be loaded", error);
            return;
        }
        safeThis->refreshSampleControls();
    });
}

void FrankensteinAudioProcessorEditor::styleSlider(juce::Slider& slider, const juce::String& suffix)
{
    slider.setSliderStyle(juce::Slider::LinearHorizontal);
    slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    slider.setColour(juce::Slider::trackColourId, accent);
    slider.setColour(juce::Slider::thumbColourId, textColour);
    slider.setColour(juce::Slider::backgroundColourId, panelRaised);
    slider.setColour(juce::Slider::textBoxTextColourId, textColour);
    slider.setTextValueSuffix(suffix);
}

void FrankensteinAudioProcessorEditor::styleCombo(juce::ComboBox& combo)
{
    combo.setColour(juce::ComboBox::backgroundColourId, panelRaised);
    combo.setColour(juce::ComboBox::textColourId, textColour);
    combo.setColour(juce::ComboBox::outlineColourId, lineColour);
    combo.setColour(juce::ComboBox::arrowColourId, accent);
    combo.setColour(juce::PopupMenu::backgroundColourId, panel);
    combo.setColour(juce::PopupMenu::textColourId, textColour);
    combo.setColour(juce::PopupMenu::highlightedBackgroundColourId, accent.darker(0.65f));
}

void FrankensteinAudioProcessorEditor::paint(juce::Graphics& g)
{
    g.fillAll(background);
    g.setColour(panel);
    g.fillRoundedRectangle(14.0f, 12.0f, static_cast<float>(getWidth() - 28), 52.0f, 9.0f);
    g.fillRoundedRectangle(14.0f, 122.0f, static_cast<float>(getWidth() - 28), 74.0f, 9.0f);
    g.fillRoundedRectangle(14.0f, 203.0f, static_cast<float>(getWidth() - 28), 58.0f, 9.0f);
    g.fillRoundedRectangle(14.0f, 266.0f, static_cast<float>(getWidth() - 28), 52.0f, 9.0f);
    g.fillRoundedRectangle(14.0f, 323.0f, static_cast<float>(getWidth() - 28), 134.0f, 9.0f);
    g.fillRoundedRectangle(14.0f, 462.0f, static_cast<float>(getWidth() - 28), 126.0f, 9.0f);
    g.setColour(lineColour);
    g.drawRoundedRectangle(14.5f, 12.5f, static_cast<float>(getWidth() - 29), 51.0f, 9.0f, 1.0f);
    g.drawRoundedRectangle(14.5f, 122.5f, static_cast<float>(getWidth() - 29), 73.0f, 9.0f, 1.0f);
    g.drawRoundedRectangle(14.5f, 203.5f, static_cast<float>(getWidth() - 29), 57.0f, 9.0f, 1.0f);
    g.drawRoundedRectangle(14.5f, 266.5f, static_cast<float>(getWidth() - 29), 51.0f, 9.0f, 1.0f);
    g.drawRoundedRectangle(14.5f, 323.5f, static_cast<float>(getWidth() - 29), 133.0f, 9.0f, 1.0f);
    g.drawRoundedRectangle(14.5f, 462.5f, static_cast<float>(getWidth() - 29), 125.0f, 9.0f, 1.0f);
    g.setColour(accent);
    g.fillRoundedRectangle(22.0f, 22.0f, 4.0f, 28.0f, 2.0f);
}

void FrankensteinAudioProcessorEditor::resized()
{
    brandLabel.setBounds(34, 16, 300, 27);
    subtitleLabel.setBounds(36, 39, 400, 17);

    runButton.setBounds(22, 79, 70, 31);
    hostSyncButton.setBounds(100, 78, 96, 32);
    patternLabel.setBounds(210, 70, 84, 14);
    patternBox.setBounds(210, 84, 84, 31);
    lengthLabel.setBounds(303, 70, 104, 14);
    lengthBox.setBounds(303, 84, 104, 31);
    tempoLabel.setBounds(418, 70, 150, 14);
    tempoSlider.setBounds(418, 87, 176, 27);
    masterLabel.setBounds(604, 70, 130, 14);
    masterSlider.setBounds(604, 87, 142, 27);
    noteLabel.setBounds(760, 70, 120, 14);
    noteInputBox.setBounds(760, 84, 104, 31);
    velocityLabel.setBounds(879, 70, 100, 14);
    velocitySlider.setBounds(879, 87, 92, 27);
    clearButton.setBounds(986, 84, 130, 31);

    trackLabel.setBounds(22, 126, 100, 14);
    selectedTrackBox.setBounds(22, 145, 96, 31);
    loadSampleButton.setBounds(128, 145, 120, 31);
    sampleNameLabel.setBounds(260, 145, 230, 31);
    sliceLabel.setBounds(502, 126, 100, 14);
    sliceBox.setBounds(502, 145, 94, 31);
    chopButton.setBounds(606, 145, 130, 31);
    waveform.setBounds(750, 132, juce::jmax(120, getWidth() - 775), 54);

    const auto viewportX = 20;
    const auto viewportWidth = getWidth() - 40;
    const auto lineNumberWidth = 54;
    const auto trackWidth = (viewportWidth - lineNumberWidth) / FrankensteinAudioProcessor::channelCount;
    for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
    {
        const auto index = static_cast<size_t>(track);
        const auto x = viewportX + lineNumberWidth + track * trackWidth;
        trackLabels[index].setBounds(x + 4, 207, 72, 15);
        trackMutes[index].setBounds(x + 3, 225, 27, 25);
        trackGains[index].setBounds(x + 32, 224, juce::jmax(40, trackWidth - 38), 26);
    }

    clipLabel.setBounds(22, 283, 140, 18);
    const auto clipStartX = 170;
    const auto clipGap = 3;
    const auto clipWidth = juce::jmax(40, (getWidth() - clipStartX - 28 - (FrankensteinAudioProcessor::patternCount - 1) * clipGap)
                                              / FrankensteinAudioProcessor::patternCount);
    for (int pattern = 0; pattern < FrankensteinAudioProcessor::patternCount; ++pattern)
        clipButtons[static_cast<size_t>(pattern)].setBounds(clipStartX + pattern * (clipWidth + clipGap), 278, clipWidth, 28);

    effectSlotBox.setBounds(22, 337, 96, 26);
    effectLabel.setBounds(128, 329, 92, 14);
    lineEffectBox.setBounds(128, 343, 132, 26);
    effectAmountLabel.setBounds(268, 329, 122, 14);
    lineEffectAmountSlider.setBounds(268, 344, 170, 25);
    selectedCellLabel.setBounds(446, 341, 190, 24);
    writeEffectButton.setBounds(644, 339, 190, 29);

    const auto paramWidth = 118;
    for (int i = 0; i < FrankensteinAudioProcessor::effectParamCount - 1; ++i)
    {
        const auto index = static_cast<size_t>(i);
        const auto x = 22 + i * paramWidth;
        effectParamLabels[index].setBounds(x, 367, paramWidth - 6, 13);
        effectParamSliders[index].setBounds(x, 381, paramWidth - 6, 22);

        effectParamLabels2[index].setBounds(x, 429, paramWidth - 6, 13);
        effectParamSliders2[index].setBounds(x, 443, paramWidth - 6, 22);
    }

    hotkeyLabel.setBounds(380, 367, juce::jmax(200, getWidth() - 404), 28);

    effectLabel2.setBounds(128, 403, 92, 14);
    lineEffectBox2.setBounds(128, 417, 132, 26);
    effectAmountLabel2.setBounds(268, 403, 122, 14);
    lineEffectAmountSlider2.setBounds(268, 418, 170, 25);

    editSectionLabel.setBounds(28, 468, getWidth() - 56, 14);

    trimStartLabel.setBounds(28, 488, 170, 13);
    trimStartSlider.setBounds(28, 502, 200, 22);
    trimEndLabel.setBounds(240, 488, 170, 13);
    trimEndSlider.setBounds(240, 502, 200, 22);
    fadeInLabel.setBounds(452, 488, 170, 13);
    fadeInSlider.setBounds(452, 502, 200, 22);
    fadeOutLabel.setBounds(664, 488, 170, 13);
    fadeOutSlider.setBounds(664, 502, 200, 22);
    clearTrimButton.setBounds(876, 500, 130, 26);

    gainLabel.setBounds(28, 530, 130, 13);
    gainSlider.setBounds(28, 544, 190, 22);
    tuneLabel.setBounds(232, 530, 220, 13);
    tuneSemiSlider.setBounds(232, 544, 190, 22);
    tuneCentsSlider.setBounds(432, 544, 180, 22);
    normalizeButton.setBounds(628, 542, 130, 26);
    reverseSampleButton.setBounds(766, 542, 110, 26);
    loopButton.setBounds(884, 542, 130, 26);

    trackerViewport.setBounds(viewportX, 598, viewportWidth, juce::jmax(200, getHeight() - 632));
    grid.setSize(viewportWidth, 31 + FrankensteinAudioProcessor::lineCount * 24);
    footerLabel.setBounds(22, getHeight() - 27, getWidth() - 44, 20);
}

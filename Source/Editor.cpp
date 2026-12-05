#include "Editor.h"

namespace
{
const auto background = juce::Colour::fromRGB(9, 10, 12);
const auto panel = juce::Colour::fromRGB(15, 17, 20);
const auto panelRaised = juce::Colour::fromRGB(22, 25, 29);
const auto lineColour = juce::Colour::fromRGB(33, 38, 44);
const auto textColour = juce::Colour::fromRGB(196, 204, 212);
const auto dimText = juce::Colour::fromRGB(96, 106, 116);
const auto accent = juce::Colour::fromRGB(126, 214, 178);
const auto warnColour = juce::Colour::fromRGB(214, 168, 106);
const auto commandColour = juce::Colour::fromRGB(176, 143, 208);

const auto trackColours = std::array<juce::Colour, 8> {
    juce::Colour::fromRGB(126, 214, 178), juce::Colour::fromRGB(122, 168, 208),
    juce::Colour::fromRGB(208, 172, 122), juce::Colour::fromRGB(176, 152, 208),
    juce::Colour::fromRGB(208, 138, 152), juce::Colour::fromRGB(122, 190, 188),
    juce::Colour::fromRGB(206, 186, 132), juce::Colour::fromRGB(154, 172, 208)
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

// The command column: name plus the letter it is written as, so the grid and
// the panel agree on what a cell shows.
juce::StringArray makeCommandNames()
{
    return { "---", "0 Arpeggio", "B Glide", "C Volume", "E Retrigger",
             "4 Vibrato", "7 Tremolo", "9 Offset", "P Pan", "J Jump", "F Break",
             "T Stretch" };
}

// One letter per command, matching the names above in order.
char commandLetter(int command)
{
    switch (command)
    {
        case FrankensteinAudioProcessor::CmdArpeggio:  return '0';
        case FrankensteinAudioProcessor::CmdGlide:     return 'B';
        case FrankensteinAudioProcessor::CmdVolume:    return 'C';
        case FrankensteinAudioProcessor::CmdRetrigger: return 'E';
        case FrankensteinAudioProcessor::CmdVibrato:   return '4';
        case FrankensteinAudioProcessor::CmdTremolo:   return '7';
        case FrankensteinAudioProcessor::CmdOffset:    return '9';
        case FrankensteinAudioProcessor::CmdPan:       return 'P';
        case FrankensteinAudioProcessor::CmdJump:      return 'J';
        case FrankensteinAudioProcessor::CmdBreak:     return 'F';
        case FrankensteinAudioProcessor::CmdStretch:   return 'T';
        default:                                       return '-';
    }
}

juce::String hexByte(int value)
{
    return juce::String::toHexString(juce::jlimit(0, 255, value)).toUpperCase().paddedLeft('0', 2);
}

juce::String commandText(const FrankensteinAudioProcessor::CommandCell& cell)
{
    if (cell.command == FrankensteinAudioProcessor::CmdNone)
        return "---";

    return juce::String::charToString(commandLetter(cell.command))
         + hexByte(cell.valueX) + hexByte(cell.valueY);
}

juce::String formatSeconds(int frames, double sampleRate)
{
    if (sampleRate <= 0.0)
        return juce::String(frames) + " fr";
    return juce::String(static_cast<double>(frames) / sampleRate, 3) + " s";
}
}

//==============================================================================
TrackerGrid::TrackerGrid(FrankensteinAudioProcessor& processorToUse) : processor(processorToUse)
{
    setSize(1000, headerHeight + FrankensteinAudioProcessor::lineCount * rowHeight);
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

void TrackerGrid::setCommandInput(FrankensteinAudioProcessor::Command command, int valueX, int valueY)
{
    inputCommand.command = juce::jlimit(0, static_cast<int>(FrankensteinAudioProcessor::numCommands) - 1,
                                        static_cast<int>(command));
    inputCommand.valueX = juce::jlimit(0, 255, valueX);
    inputCommand.valueY = juce::jlimit(0, 255, valueY);
}

void TrackerGrid::applyCommandToSelectedLine()
{
    if (selectedLine < 0 || selectedTrack < 0)
        return;

    auto cell = processor.getCell(processor.getCurrentPattern(), selectedTrack, selectedLine);

    // Update overwrites whatever the line holds: the values being edited are
    // what the line should now carry, whether or not a command was there
    // before. An empty selection clears the line.
    cell.command = inputCommand;

    processor.setCell(processor.getCurrentPattern(), selectedTrack, selectedLine, cell);
    repaint();
    if (onCellSelected)
        onCellSelected(selectedLine, selectedTrack);
}

void TrackerGrid::toggleCommandOnSelectedLine()
{
    if (selectedLine < 0 || selectedTrack < 0)
        return;

    auto cell = processor.getCell(processor.getCurrentPattern(), selectedTrack, selectedLine);

    // Write toggles: pressing it on a line that already carries the chosen
    // command clears it, so the same control adds and removes.
    if (cell.command.command == inputCommand.command
        && inputCommand.command != FrankensteinAudioProcessor::CmdNone)
    {
        cell.command = {};
    }
    else
    {
        cell.command = inputCommand;
    }

    processor.setCell(processor.getCurrentPattern(), selectedTrack, selectedLine, cell);
    repaint();
    if (onCellSelected)
        onCellSelected(selectedLine, selectedTrack);
}

void TrackerGrid::copyPatternToPattern(int fromPattern, int toPattern)
{
    if (fromPattern == toPattern)
        return;
    if (fromPattern < 0 || fromPattern >= FrankensteinAudioProcessor::patternCount)
        return;
    if (toPattern < 0 || toPattern >= FrankensteinAudioProcessor::patternCount)
        return;

    const auto length = processor.getPatternLength();

    // Every track and line is copied, clearing lines the source leaves empty so
    // the target becomes an exact copy rather than a merge.
    for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
    {
        for (int line = 0; line < length; ++line)
        {
            const auto cell = processor.getCell(fromPattern, track, line);
            processor.setCell(toPattern, track, line, cell);
        }
        for (int line = length; line < FrankensteinAudioProcessor::lineCount; ++line)
            processor.setCell(toPattern, track, line, {});
    }

    repaint();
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
    g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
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
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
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

        // A single click highlights the whole line across every track.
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
        g.setFont(juce::Font(juce::FontOptions(10.0f, line % 16 == 0 ? juce::Font::bold : juce::Font::plain)));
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
            const auto hasCommand = cell.command.command != FrankensteinAudioProcessor::CmdNone;

            if (cell.note < 0 && !hasCommand)
                continue;

            const auto cellBounds = juce::Rectangle<float>(x + 4.0f, static_cast<float>(y + 3), trackWidth - 8.0f,
                                                            static_cast<float>(rowHeight - 6));
            g.setColour(trackColours[static_cast<size_t>(track)].withAlpha(hasCommand ? 0.22f : 0.14f));
            g.fillRoundedRectangle(cellBounds, 3.0f);
            g.setColour(trackColours[static_cast<size_t>(track)]);
            g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));

            const auto value = cell.note < 0
                ? juce::String("---")
                : noteName(cell.note) + " " + juce::String(cell.slice + 1).paddedLeft('0', 2)
                      + " " + hexByte(cell.velocity);
            auto textBounds = cellBounds.toNearestInt().reduced(4, 0);
            if (hasCommand)
                textBounds.setRight(textBounds.getRight() - 44);
            g.drawText(value, textBounds, juce::Justification::centredLeft, true);

            if (hasCommand)
            {
                g.setColour(commandColour);
                g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
                auto commandBounds = cellBounds.toNearestInt().reduced(2, 0);
                commandBounds.setLeft(commandBounds.getRight() - 42);
                g.drawText(commandText(cell.command), commandBounds,
                           juce::Justification::centredRight, true);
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

    if (event.mods.isShiftDown())
    {
        auto cell = processor.getCell(processor.getCurrentPattern(), track, line);
        if (cell.note < 0)
            return;

        const auto direction = wheel.deltaY > 0.0f ? 1 : -1;
        cell.note = juce::jlimit(0, 127, cell.note + direction);
        processor.setCell(processor.getCurrentPattern(), track, line, cell);
        repaint();
        return;
    }

    auto cell = processor.getCell(processor.getCurrentPattern(), track, line);
    if (cell.note < 0)
        return;

    const auto slices = juce::jmax(1, processor.getSliceCount(track));
    const auto direction = wheel.deltaY > 0.0f ? 1 : -1;
    cell.slice = (cell.slice + direction + slices) % slices;
    processor.setCell(processor.getCurrentPattern(), track, line, cell);
    repaint();
}

//==============================================================================
SampleWaveformView::SampleWaveformView(FrankensteinAudioProcessor& processorToUse)
    : processor(processorToUse)
{
    setWantsKeyboardFocus(false);
}

void SampleWaveformView::parentHierarchyChanged()
{
    if (isShowing() && !isTimerRunning())
        startTimerHz(30);
}

void SampleWaveformView::setTrack(int trackToUse)
{
    track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, trackToUse);
    refreshSampleBounds();
    repaint();
}

void SampleWaveformView::refreshSampleBounds()
{
    const auto sample = processor.getSampleView(track);
    sampleFrames = sample.buffer != nullptr ? sample.buffer->getNumSamples() : 0;

    const auto settings = sample.settings;
    const auto total = juce::jmax(1, sampleFrames);
    regionStartFraction = static_cast<float>(settings.startFrame) / static_cast<float>(total);
    regionEndFraction = static_cast<float>(settings.endFrame > 0 ? settings.endFrame : total)
                      / static_cast<float>(total);
}

void SampleWaveformView::timerCallback()
{
    const auto sample = processor.getSampleView(track);
    const auto playing = sample.playingSlice;
    if (playing != playingSliceShown)
    {
        playingSliceShown = playing;
        repaint();
    }
}

void SampleWaveformView::paint(juce::Graphics& g)
{
    inner = getLocalBounds().toFloat().reduced(10.0f, 8.0f);

    g.setColour(juce::Colour::fromRGB(12, 14, 17));
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 4.0f);

    const auto sample = processor.getSampleView(track);
    if (sample.buffer == nullptr || sample.buffer->getNumSamples() <= 0)
    {
        g.setColour(dimText);
        g.setFont(juce::Font(juce::FontOptions(11.0f)));
        g.drawText("Load a WAV/FLAC/OGG sample to edit its data", inner, juce::Justification::centred);
        return;
    }

    const auto frames = sample.buffer->getNumSamples();
    const auto settings = sample.settings;

    // Waveform outline over the whole file, so the trimmed-away parts stay
    // visible as context.
    const auto centreY = inner.getCentreY();
    const auto halfHeight = inner.getHeight() * 0.44f;
    juce::Path outline;
    const auto steps = juce::jmax(2, static_cast<int>(inner.getWidth()));
    for (int i = 0; i < steps; ++i)
    {
        const auto fraction = static_cast<float>(i) / static_cast<float>(steps - 1);
        const auto frame = juce::jlimit(0, frames - 1, static_cast<int>(fraction * static_cast<float>(frames)));

        auto peak = 0.0f;
        auto lowest = 0.0f;
        const auto step = juce::jmax(1, frames / juce::jmax(1, steps));
        for (int s = 0; s < 6 && frame + s * step < frames; ++s)
        {
            peak = juce::jmax(peak, sample.buffer->getSample(0, juce::jlimit(0, frames - 1, frame + s * step)));
            lowest = juce::jmin(lowest, sample.buffer->getSample(0, juce::jlimit(0, frames - 1, frame + s * step)));
        }

        const auto x = inner.getX() + fraction * inner.getWidth();
        const auto yTop = centreY - peak * halfHeight;
        const auto yBottom = centreY - lowest * halfHeight;
        outline.startNewSubPath(x, yTop);
        outline.lineTo(x, yBottom);
    }

    g.setColour(accent.withAlpha(0.75f));
    g.strokePath(outline, juce::PathStrokeType(1.0f));

    // Slice markers, draggable.
    const auto sliceCount = juce::jmax(1, settings.slicePointCount - 1);
    for (int i = 0; i <= sliceCount; ++i)
    {
        const auto fraction = settings.slicePoints[static_cast<size_t>(i)];
        const auto x = inner.getX() + fraction * inner.getWidth();
        const auto isPlaying = i - 1 == sample.playingSlice;
        g.setColour(isPlaying ? accent : juce::Colour::fromRGB(126, 214, 178).withAlpha(0.4f));
        g.drawVerticalLine(static_cast<int>(x), inner.getY(), inner.getBottom());
    }

    // The slice sounding right now, filled across its span.
    if (sample.playingSlice >= 0 && sample.playingSlice < sliceCount)
    {
        const auto startFraction = settings.slicePoints[static_cast<size_t>(sample.playingSlice)];
        const auto endFraction = settings.slicePoints[static_cast<size_t>(sample.playingSlice + 1)];
        const auto x1 = inner.getX() + startFraction * inner.getWidth();
        const auto x2 = inner.getX() + endFraction * inner.getWidth();
        g.setColour(accent.withAlpha(0.13f));
        g.fillRect(juce::Rectangle<float>(x1, inner.getY(), x2 - x1, inner.getHeight()));
    }

    // Trim handles.
    const auto trimStartX = inner.getX() + regionStartFraction * inner.getWidth();
    const auto trimEndX = inner.getX() + regionEndFraction * inner.getWidth();
    g.setColour(warnColour);
    g.fillRect(juce::Rectangle<float>(trimStartX - 2.0f, inner.getY(), 4.0f, inner.getHeight()));
    g.fillRect(juce::Rectangle<float>(trimEndX - 2.0f, inner.getY(), 4.0f, inner.getHeight()));
}

float SampleWaveformView::fractionForX(float x) const
{
    if (inner.getWidth() <= 0.0f)
        return 0.0f;
    return juce::jlimit(0.0f, 1.0f, (x - inner.getX()) / inner.getWidth());
}

float SampleWaveformView::xForFraction(float fraction) const
{
    return inner.getX() + fraction * inner.getWidth();
}

bool SampleWaveformView::hitTestMarker(juce::Point<int> position, int& markerIndex) const
{
    const auto sample = processor.getSampleView(track);
    const auto sliceCount = juce::jmax(1, sample.settings.slicePointCount - 1);
    auto best = -1;
    auto bestDistance = 6.0f;

    for (int i = 0; i <= sliceCount; ++i)
    {
        const auto x = xForFraction(sample.settings.slicePoints[static_cast<size_t>(i)]);
        const auto distance = std::abs(position.x - x);
        if (distance < bestDistance)
        {
            bestDistance = distance;
            best = i;
        }
    }

    markerIndex = best;
    return best >= 0;
}

void SampleWaveformView::applyMarkerDrag(int markerIndex, float fraction)
{
    const auto sample = processor.getSampleView(track);
    const auto sliceCount = juce::jmax(1, sample.settings.slicePointCount - 1);

    if (markerIndex == 0 || markerIndex == sliceCount)
        return;

    processor.setSlicePoint(track, markerIndex, fraction);
    if (onEdit)
        onEdit();
}

void SampleWaveformView::mouseDown(const juce::MouseEvent& event)
{
    int marker = -1;
    if (hitTestMarker(event.getPosition(), marker))
    {
        draggingMarker = marker;
        applyMarkerDrag(marker, fractionForX(static_cast<float>(event.x)));
    }
}

void SampleWaveformView::mouseDrag(const juce::MouseEvent& event)
{
    if (draggingMarker >= 0)
        applyMarkerDrag(draggingMarker, fractionForX(static_cast<float>(event.x)));
}

void SampleWaveformView::mouseUp(const juce::MouseEvent&)
{
    draggingMarker = -1;
}

void SampleWaveformView::mouseMove(const juce::MouseEvent&)
{
    int marker = -1;
    const auto hovering = hitTestMarker(getMouseXYRelative(), marker);
    if (hovering != (hoverMarker >= 0))
    {
        hoverMarker = hovering ? marker : -1;
        setMouseCursor(hovering ? juce::MouseCursor::LeftRightResizeCursor
                                : juce::MouseCursor::NormalCursor);
    }
}

void SampleWaveformView::mouseDoubleClick(const juce::MouseEvent& event)
{
    int marker = -1;
    if (hitTestMarker(event.getPosition(), marker))
        applyMarkerDrag(marker, fractionForX(static_cast<float>(event.x)));
}

//==============================================================================
void FrankensteinAudioProcessorEditor::styleSlider(juce::Slider& slider, const juce::String& suffix)
{
    slider.setSliderStyle(juce::Slider::LinearHorizontal);
    slider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 56, 18);
    slider.setColour(juce::Slider::trackColourId, juce::Colour::fromRGB(126, 214, 178).withAlpha(0.5f));
    slider.setColour(juce::Slider::thumbColourId, juce::Colour::fromRGB(126, 214, 178));
    slider.setColour(juce::Slider::textBoxTextColourId, textColour);
    slider.setColour(juce::Slider::textBoxBackgroundColourId, panelRaised);
    slider.setColour(juce::Slider::textBoxOutlineColourId, lineColour);
    if (suffix.isNotEmpty())
        slider.setTextValueSuffix(suffix);
}

void FrankensteinAudioProcessorEditor::styleCombo(juce::ComboBox& combo)
{
    combo.setColour(juce::ComboBox::backgroundColourId, panelRaised);
    combo.setColour(juce::ComboBox::textColourId, textColour);
    combo.setColour(juce::ComboBox::outlineColourId, lineColour);
    combo.setColour(juce::ComboBox::arrowColourId, dimText);
}

FrankensteinAudioProcessorEditor::FrankensteinAudioProcessorEditor(FrankensteinAudioProcessor& processorToUse)
    : AudioProcessorEditor(&processorToUse), processor(processorToUse), grid(processorToUse),
      waveform(processorToUse)
{
    setSize(1280, 900);
    setWantsKeyboardFocus(true);

    addAndMakeVisible(gridViewport);
    gridViewport.setViewedComponent(&grid, false);
    gridViewport.setScrollBarsShown(true, false);
    gridViewport.setScrollOnDragEnabled(false);

    addAndMakeVisible(waveform);
    waveform.onEdit = [this] { refreshSampleControls(); };

    addAndMakeVisible(runButton);
    addAndMakeVisible(hostSyncButton);
    addAndMakeVisible(patternBox);
    addAndMakeVisible(lengthBox);
    addAndMakeVisible(selectedTrackBox);
    addAndMakeVisible(sliceBox);
    addAndMakeVisible(noteInputBox);
    addAndMakeVisible(commandBox);
    addAndMakeVisible(commandValueX);
    addAndMakeVisible(commandValueY);

    for (auto* button : { &loadSampleButton, &chopButton, &clearButton, &writeCommandButton, &updateCommandButton,
                          &libraryFolderButton, &libraryRefreshButton, &saveChopsButton })
    {
        button->setColour(juce::TextButton::buttonColourId, panelRaised);
        button->setColour(juce::TextButton::textColourOffId, textColour);
        addAndMakeVisible(*button);
    }
    chopButton.setTooltip("Redistribute the slice markers evenly across the trimmed region");
    updateCommandButton.setTooltip("Overwrite the highlighted line with the chosen command and its values");
    writeCommandButton.setTooltip("Add the chosen command to the highlighted line, or clear it if it is already there");
    libraryFolderButton.setTooltip("Choose the folder the sample library reads from");
    libraryRefreshButton.setTooltip("Rescan the library folder");
    saveChopsButton.setTooltip("Write the sample and one file per slice into the library folder");

    setupLabel(libraryLabel, "SAMPLE LIBRARY  -  choose a folder to browse");
    libraryList.setColour(juce::ListBox::backgroundColourId, panel);
    libraryList.setColour(juce::ListBox::outlineColourId, lineColour);
    libraryList.setOutlineThickness(1);
    libraryList.setRowHeight(20);
    addAndMakeVisible(libraryList);

    // Pattern copy: choose a source and a target, then copy the whole pattern.
    setupLabel(copyLabel, "COPY PATTERN");
    for (int pattern = 0; pattern < FrankensteinAudioProcessor::patternCount; ++pattern)
    {
        copyFromBox.addItem(juce::String(pattern + 1).paddedLeft('0', 2), pattern + 1);
        copyToBox.addItem(juce::String(pattern + 1).paddedLeft('0', 2), pattern + 1);
    }
    copyFromBox.setSelectedId(1, juce::dontSendNotification);
    copyToBox.setSelectedId(2, juce::dontSendNotification);
    styleCombo(copyFromBox);
    styleCombo(copyToBox);
    addAndMakeVisible(copyFromBox);
    addAndMakeVisible(copyToBox);
    addAndMakeVisible(copyPatternButton);
    copyPatternButton.setColour(juce::TextButton::buttonColourId, panelRaised);
    copyPatternButton.setColour(juce::TextButton::textColourOffId, textColour);

    setupLabel(brandLabel, "FRANKENSTEIN TRACKER");
    setupLabel(subtitleLabel, "SAMPLE TRACKER  -  8 TRACKS  -  ONE COMMAND COLUMN PER LINE");
    setupLabel(patternLabel, "PATTERN");
    setupLabel(clipLabel, "CLIP LAUNCHER");
    setupLabel(effectLabel, "COMMAND");
    setupLabel(commandValueXLabel, "VALUE X");
    setupLabel(commandValueYLabel, "VALUE Y");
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
    setupLabel(lengthLabel, "LINES");
    setupLabel(footerLabel, "");
    setupLabel(hotkeyLabel, "");

    // The footer names the controls so the grid's mouse handling is discoverable.
    footerLabel.setText("CLICK: highlight line   DOUBLE CLICK: write / clear note   WHEEL: slice   SHIFT + WHEEL: transpose   RIGHT CLICK: clear cell",
                        juce::dontSendNotification);

    for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
    {
        auto& label = trackLabels[static_cast<size_t>(track)];
        setupLabel(label, "TRACK " + juce::String(track + 1).paddedLeft('0', 2));

        auto& gain = trackGains[static_cast<size_t>(track)];
        gain.setSliderStyle(juce::Slider::LinearHorizontal);
        gain.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        gain.setColour(juce::Slider::trackColourId, trackColours[static_cast<size_t>(track)].withAlpha(0.5f));
        gain.setColour(juce::Slider::thumbColourId, trackColours[static_cast<size_t>(track)]);
        addAndMakeVisible(gain);

        auto& mute = trackMutes[static_cast<size_t>(track)];
        mute.setButtonText("");
        mute.setColour(juce::ToggleButton::tickColourId, trackColours[static_cast<size_t>(track)]);
        addAndMakeVisible(mute);
    }

    for (int pattern = 0; pattern < FrankensteinAudioProcessor::patternCount; ++pattern)
    {
        auto& button = clipButtons[static_cast<size_t>(pattern)];
        button.setButtonText(juce::String(pattern + 1).paddedLeft('0', 2));
        button.setColour(juce::TextButton::buttonColourId, panelRaised);
        button.setColour(juce::TextButton::textColourOffId, textColour);
        addAndMakeVisible(button);
        button.onClick = [this, pattern]
        {
            processor.parameters.getParameter("pattern")->setValueNotifyingHost(
                static_cast<float>(pattern) / static_cast<float>(FrankensteinAudioProcessor::patternCount - 1));
            refreshClipButtons();
        };
    }

    // Sample edit controls.
    for (auto* slider : { &trimStartSlider, &trimEndSlider, &fadeInSlider, &fadeOutSlider,
                          &gainSlider, &tuneSemiSlider, &tuneCentsSlider })
    {
        styleSlider(*slider);
        addAndMakeVisible(*slider);
    }
    trimStartSlider.setRange(0.0, 100.0, 0.1);
    trimEndSlider.setRange(0.0, 100.0, 0.1);
    fadeInSlider.setRange(0.0, 100.0, 0.1);
    fadeOutSlider.setRange(0.0, 100.0, 0.1);
    gainSlider.setRange(0.0, 4.0, 0.01);
    tuneSemiSlider.setRange(-24.0, 24.0, 1.0);
    tuneCentsSlider.setRange(-100.0, 100.0, 1.0);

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

    styleSlider(velocitySlider);
    styleSlider(tempoSlider);
    styleSlider(masterSlider);
    addAndMakeVisible(velocitySlider);
    addAndMakeVisible(tempoSlider);
    addAndMakeVisible(masterSlider);
    velocitySlider.setRange(1.0, 127.0, 1.0);
    tempoSlider.setRange(40.0, 240.0, 0.1);
    masterSlider.setRange(0.0, 1.0, 0.01);

    styleSlider(commandValueX);
    styleSlider(commandValueY);
    commandValueX.setRange(0.0, 15.0, 1.0);
    commandValueY.setRange(0.0, 15.0, 1.0);
    addAndMakeVisible(commandValueX);
    addAndMakeVisible(commandValueY);

    for (const auto& name : makePatternNames())
        patternBox.addItem(name, patternBox.getNumItems() + 1);
    for (const auto& name : makeLengthNames())
        lengthBox.addItem(name, lengthBox.getNumItems() + 1);
    for (int track = 1; track <= FrankensteinAudioProcessor::channelCount; ++track)
        selectedTrackBox.addItem("Track " + juce::String(track).paddedLeft('0', 2), track);
    for (int count : { 1, 2, 4, 8, 16, 32 })
        sliceBox.addItem(juce::String(count) + " slices", count == 1 ? 1 : (count == 2 ? 2 : (count == 4 ? 3 : (count == 8 ? 4 : (count == 16 ? 5 : 6)))));
    for (const auto& name : makeCommandNames())
        commandBox.addItem(name, commandBox.getNumItems() + 1);
    for (int note = 0; note < 128; ++note)
        noteInputBox.addItem(juce::MidiMessage::getMidiNoteName(note, true, true, 3), note + 1);

    patternBox.setSelectedId(1, juce::dontSendNotification);
    lengthBox.setSelectedId(3, juce::dontSendNotification);
    selectedTrackBox.setSelectedId(1, juce::dontSendNotification);
    sliceBox.setSelectedId(5, juce::dontSendNotification);
    noteInputBox.setSelectedId(61, juce::dontSendNotification);
    commandBox.setSelectedId(1, juce::dontSendNotification);

    styleCombo(patternBox);
    styleCombo(lengthBox);
    styleCombo(selectedTrackBox);
    styleCombo(sliceBox);
    styleCombo(noteInputBox);
    styleCombo(commandBox);

    patternAttachment = std::make_unique<ComboAttachment>(processor.parameters, "pattern", patternBox);
    lengthAttachment = std::make_unique<ComboAttachment>(processor.parameters, "length", lengthBox);
    runAttachment = std::make_unique<ButtonAttachment>(processor.parameters, "run", runButton);
    syncAttachment = std::make_unique<ButtonAttachment>(processor.parameters, "hostSync", hostSyncButton);
    tempoAttachment = std::make_unique<SliderAttachment>(processor.parameters, "tempo", tempoSlider);
    masterAttachment = std::make_unique<SliderAttachment>(processor.parameters, "master", masterSlider);

    for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
    {
        const auto index = static_cast<size_t>(track);
        trackGainAttachments[index] = std::make_unique<SliderAttachment>(
            processor.parameters, "volume" + juce::String(track + 1), trackGains[index]);
        trackMuteAttachments[index] = std::make_unique<ButtonAttachment>(
            processor.parameters, "mute" + juce::String(track + 1), trackMutes[index]);
    }

    patternBox.onChange = [this] { refreshClipButtons(); grid.repaint(); };
    lengthBox.onChange = [this] { grid.repaint(); };
    selectedTrackBox.onChange = [this]
    {
        const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
        grid.setSelectedTrack(track);
        refreshSampleControls();
    };
    sliceBox.onChange = [this]
    {
        const auto selected = sliceBox.getSelectedId();
        static constexpr int choices[] { 1, 2, 4, 8, 16, 32 };
        const auto count = choices[juce::jlimit(0, 5, selected - 1)];
        const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
        processor.setSliceCount(track, count);
        refreshSampleControls();
    };

    grid.onTrackSelected = [this](int track)
    {
        selectedTrackBox.setSelectedId(track + 1, juce::dontSendNotification);
        refreshSampleControls();
    };
    grid.onCellSelected = [this](int line, int track) { refreshCellSelection(line, track); };

    loadSampleButton.onClick = [this] { chooseSampleFile(); };
    libraryFolderButton.onClick = [this] { chooseLibraryFolder(); };
    libraryRefreshButton.onClick = [this] { refreshLibraryList(); };
    saveChopsButton.onClick = [this] { exportChops(); };

    libraryModel = std::make_unique<LibraryListModel>(processor);
    libraryModel->onEntryDoubleClicked = [this](const juce::String& name)
    {
        loadLibraryEntryNamed(name);
    };
    libraryList.setModel(libraryModel.get());
    refreshLibraryList();

    chopButton.onClick = [this]
    {
        const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
        processor.setSliceCount(track, sliceBox.getSelectedId());
        waveform.repaint();
        grid.repaint();
        refreshSampleControls();
    };
    updateCommandButton.onClick = [this] { grid.applyCommandToSelectedLine(); };
    writeCommandButton.onClick = [this] { grid.toggleCommandOnSelectedLine(); };
    copyPatternButton.onClick = [this]
    {
        grid.copyPatternToPattern(copyFromBox.getSelectedId() - 1, copyToBox.getSelectedId() - 1);
        refreshClipButtons();
    };

    normalizeButton.onClick = [this]
    {
        const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
        processor.normaliseSample(track);
        refreshSampleControls();
    };
    reverseSampleButton.onClick = [this]
    {
        const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
        processor.reverseSample(track);
        refreshSampleControls();
    };
    clearTrimButton.onClick = [this]
    {
        const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
        processor.clearTrim(track);
        refreshSampleControls();
    };
    loopButton.onClick = [this]
    {
        const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
        auto settings = processor.getSampleSettings(track);
        settings.loopSlices = loopButton.getToggleState();
        processor.setSampleSettings(track, settings);
    };

    // Sample edit sliders write straight back into the track settings.
    trimStartSlider.onValueChange = [this] { commitSampleSettings(); };
    trimEndSlider.onValueChange = [this] { commitSampleSettings(); };
    fadeInSlider.onValueChange = [this] { commitSampleSettings(); };
    fadeOutSlider.onValueChange = [this] { commitSampleSettings(); };
    gainSlider.onValueChange = [this] { commitSampleSettings(); };
    tuneSemiSlider.onValueChange = [this] { commitSampleSettings(); };
    tuneCentsSlider.onValueChange = [this] { commitSampleSettings(); };

    commandBox.onChange = [this] { refreshCommandPanel(); };
    commandValueX.onValueChange = [this] { refreshCommandPanel(); };
    commandValueY.onValueChange = [this] { refreshCommandPanel(); };

    noteInputBox.onChange = [this]
    {
        const auto note = noteInputBox.getSelectedId() - 1;
        grid.setNoteInput(note, static_cast<int>(velocitySlider.getValue()), sliceBox.getSelectedId() - 1);
    };
    velocitySlider.onValueChange = [this]
    {
        const auto note = noteInputBox.getSelectedId() - 1;
        grid.setNoteInput(note, static_cast<int>(velocitySlider.getValue()), sliceBox.getSelectedId() - 1);
    };

    clearButton.onClick = [this]
    {
        processor.clearCurrentPattern();
        grid.repaint();
        refreshClipButtons();
    };

    refreshSampleControls();
    refreshCommandPanel();
    refreshClipButtons();
    refreshCellSelection(0, 0);
}

// ---- sample library panel -------------------------------------------------

LibraryListModel::LibraryListModel(FrankensteinAudioProcessor& processorToUse)
    : processor(processorToUse)
{
}

int LibraryListModel::getNumRows()
{
    return processor.getLibraryEntries().size();
}

void LibraryListModel::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (row < 0 || row >= getNumRows())
        return;

    if (selected)
    {
        g.setColour(accent.withAlpha(0.18f));
        g.fillRect(0, 0, width, height);
    }

    g.setColour(textColour);
    g.setFont(juce::Font(juce::FontOptions(11.0f)));
    g.drawText(processor.getLibraryEntries()[row], 6, 0, width - 12, height,
               juce::Justification::centredLeft, true);
}

void LibraryListModel::listBoxItemDoubleClicked(int row, const juce::MouseEvent&)
{
    if (row < 0 || row >= getNumRows())
        return;
    if (onEntryDoubleClicked)
        onEntryDoubleClicked(processor.getLibraryEntries()[row]);
}

void FrankensteinAudioProcessorEditor::refreshLibraryList()
{
    const auto folder = processor.getLibraryFolder();
    libraryFolderButton.setButtonText(folder.isDirectory() ? folder.getFileName()
                                                           : "LIBRARY FOLDER");

    const auto entries = processor.getLibraryEntries();
    libraryLabel.setText(entries.isEmpty()
                             ? "SAMPLE LIBRARY  -  choose a folder to browse"
                             : "SAMPLE LIBRARY  -  " + juce::String(entries.size())
                                   + (entries.size() == 1 ? " file" : " files")
                                   + "  -  double-click to load into the selected track",
                         juce::dontSendNotification);
    libraryList.updateContent();
    libraryList.repaint();
}

void FrankensteinAudioProcessorEditor::chooseLibraryFolder()
{
    libraryChooser = std::make_unique<juce::FileChooser>("Choose the sample library folder",
                                                         processor.getLibraryFolder(),
                                                         juce::String(), true);
    juce::Component::SafePointer<FrankensteinAudioProcessorEditor> safeThis(this);
    libraryChooser->launchAsync(juce::FileBrowserComponent::openMode
                                    | juce::FileBrowserComponent::canSelectDirectories,
                                [safeThis](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;

        const auto folder = chooser.getResult();
        if (!folder.isDirectory())
            return;

        safeThis->processor.setLibraryFolder(folder, true);
        safeThis->refreshLibraryList();
    });
}

void FrankensteinAudioProcessorEditor::loadLibraryEntryNamed(const juce::String& name)
{
    const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1,
                                    selectedTrackBox.getSelectedId() - 1);
    juce::String error;
    if (!processor.loadLibraryEntry(track, name, error))
    {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                                               "Sample could not be loaded", error);
        return;
    }
    refreshSampleControls();
}

void FrankensteinAudioProcessorEditor::exportChops()
{
    const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1,
                                    selectedTrackBox.getSelectedId() - 1);
    juce::String error;
    const auto result = processor.exportCurrentSample(track, error);
    if (result.isEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
                                               "Chops were not saved", error);
        return;
    }

    // The export reports the folder it wrote to and how many chop files landed.
    const auto folder = result.upToFirstOccurrenceOf("|", false, false);
    const auto count = result.fromFirstOccurrenceOf("|", false, false);
    juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon,
                                           "Chops saved",
                                           count + " chop files written to\n" + folder);
    refreshLibraryList();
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

void FrankensteinAudioProcessorEditor::refreshSampleEditLabels()
{
    const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
    const auto sample = processor.getSampleView(track);
    const auto settings = sample.settings;
    const auto rate = sample.sampleRate > 0.0 ? sample.sampleRate : 44100.0;

    const auto trimInFrames = juce::jmax(0, settings.startFrame);
    const auto trimOutFrames = settings.endFrame > 0 ? settings.endFrame : (sample.buffer != nullptr ? sample.buffer->getNumSamples() : 0);
    const auto fadeInFrames = static_cast<int>(settings.fadeInFrames);
    const auto fadeOutFrames = static_cast<int>(settings.fadeOutFrames);

    trimStartLabel.setText("TRIM IN  " + formatSeconds(trimInFrames, rate), juce::dontSendNotification);
    trimEndLabel.setText("TRIM OUT  " + formatSeconds(trimOutFrames, rate), juce::dontSendNotification);
    fadeInLabel.setText("FADE IN  " + formatSeconds(fadeInFrames, rate), juce::dontSendNotification);
    fadeOutLabel.setText("FADE OUT  " + formatSeconds(fadeOutFrames, rate), juce::dontSendNotification);
    gainLabel.setText("GAIN  " + juce::String(settings.gain, 2) + " x", juce::dontSendNotification);
    tuneLabel.setText("TUNE  " + juce::String(settings.tuneSemitones) + " st "
                      + juce::String(settings.tuneCents) + " c", juce::dontSendNotification);

    updatingFromModel = true;
    if (sample.buffer != nullptr)
    {
        const auto total = juce::jmax(1, sample.buffer->getNumSamples());
        trimStartSlider.setValue(static_cast<double>(settings.startFrame) / static_cast<double>(total) * 100.0, juce::dontSendNotification);
        trimEndSlider.setValue(static_cast<double>(settings.endFrame > 0 ? settings.endFrame : total) / static_cast<double>(total) * 100.0, juce::dontSendNotification);
        fadeInSlider.setValue(static_cast<double>(settings.fadeInFrames) / static_cast<double>(total) * 100.0, juce::dontSendNotification);
        fadeOutSlider.setValue(static_cast<double>(settings.fadeOutFrames) / static_cast<double>(total) * 100.0, juce::dontSendNotification);
    }
    gainSlider.setValue(static_cast<double>(settings.gain), juce::dontSendNotification);
    tuneSemiSlider.setValue(static_cast<double>(settings.tuneSemitones), juce::dontSendNotification);
    tuneCentsSlider.setValue(static_cast<double>(settings.tuneCents), juce::dontSendNotification);
    loopButton.setToggleState(settings.loopSlices, juce::dontSendNotification);
    updatingFromModel = false;
}

void FrankensteinAudioProcessorEditor::commitSampleSettings()
{
    if (updatingFromModel)
        return;

    const auto track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, selectedTrackBox.getSelectedId() - 1);
    const auto sample = processor.getSampleView(track);
    if (sample.buffer == nullptr)
        return;

    auto settings = processor.getSampleSettings(track);
    const auto total = static_cast<float>(juce::jmax(1, sample.buffer->getNumSamples()));

    settings.startFrame = juce::roundToInt(static_cast<float>(trimStartSlider.getValue()) / 100.0f * total);
    settings.endFrame = juce::roundToInt(static_cast<float>(trimEndSlider.getValue()) / 100.0f * total);
    settings.fadeInFrames = static_cast<float>(fadeInSlider.getValue()) / 100.0f * total;
    settings.fadeOutFrames = static_cast<float>(fadeOutSlider.getValue()) / 100.0f * total;
    settings.gain = static_cast<float>(gainSlider.getValue());
    settings.tuneSemitones = juce::roundToInt(tuneSemiSlider.getValue());
    settings.tuneCents = juce::roundToInt(tuneCentsSlider.getValue());

    processor.setSampleSettings(track, settings);
    waveform.repaint();
    refreshSampleEditLabels();
}

void FrankensteinAudioProcessorEditor::refreshCommandPanel()
{
    const auto selected = juce::jlimit(0, static_cast<int>(FrankensteinAudioProcessor::numCommands) - 1,
                                       commandBox.getSelectedId() - 1);
    commandBox.setSelectedId(selected + 1, juce::dontSendNotification);

    grid.setCommandInput(static_cast<FrankensteinAudioProcessor::Command>(selected),
                         static_cast<int>(commandValueX.getValue()),
                         static_cast<int>(commandValueY.getValue()));

    const auto letter = [](int command)
    {
        switch (command)
        {
            case FrankensteinAudioProcessor::CmdArpeggio:  return "0xy  cycle x then y";
            case FrankensteinAudioProcessor::CmdGlide:     return "Bxx  slide to next note";
            case FrankensteinAudioProcessor::CmdVolume:    return "Cxy  set this step level";
            case FrankensteinAudioProcessor::CmdRetrigger: return "Exy  x repeats over y rows";
            case FrankensteinAudioProcessor::CmdVibrato:   return "4xy  pitch mod, x speed y depth";
            case FrankensteinAudioProcessor::CmdTremolo:   return "7xy  level mod, x speed y depth";
            case FrankensteinAudioProcessor::CmdOffset:    return "9xx  start into the slice";
            case FrankensteinAudioProcessor::CmdPan:       return "Pxy  stereo position";
            case FrankensteinAudioProcessor::CmdJump:      return "Jxx  jump to position";
            case FrankensteinAudioProcessor::CmdBreak:     return "Fxx  break after row";
            case FrankensteinAudioProcessor::CmdStretch:   return "Txy  x stretch  y grain";
            default:                                       return "---";
        }
    };

    selectedCellLabel.setText(juce::String("LINE ").paddedLeft(' ', 3)
                              + juce::String(grid.getSelectedLine() + 1).paddedLeft('0', 3)
                              + "  /  TRACK " + juce::String(grid.getSelectedTrack() + 1).paddedLeft('0', 2)
                              + "      " + commandLetter(commandBox.getSelectedId() - 1)
                              + "      " + commandText(grid.getSelectedTrack() >= 0 ? FrankensteinAudioProcessor::CommandCell {} : FrankensteinAudioProcessor::CommandCell {}),
                              juce::dontSendNotification);

    juce::ignoreUnused(letter);
}

void FrankensteinAudioProcessorEditor::refreshClipButtons()
{
    const auto current = processor.getCurrentPattern();
    for (int pattern = 0; pattern < FrankensteinAudioProcessor::patternCount; ++pattern)
    {
        auto& button = clipButtons[static_cast<size_t>(pattern)];
        const auto active = pattern == current;
        button.setColour(juce::TextButton::buttonColourId, active ? accent.withAlpha(0.35f) : panelRaised);
        button.setColour(juce::TextButton::textColourOffId, active ? textColour : dimText);
    }
}

void FrankensteinAudioProcessorEditor::refreshCellSelection(int line, int track)
{
    selectedCellLabel.setText("LINE " + juce::String(line + 1).paddedLeft('0', 3)
                              + "  /  TRACK " + juce::String(track + 1).paddedLeft('0', 2),
                              juce::dontSendNotification);
}

void FrankensteinAudioProcessorEditor::setupLabel(juce::Label& label, const juce::String& text)
{
    label.setText(text, juce::dontSendNotification);
    label.setColour(juce::Label::textColourId, dimText);
    label.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
    label.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(label);
}

void FrankensteinAudioProcessorEditor::resized()
{
    const auto left = 22;

    brandLabel.setBounds(34, 14, 340, 26);
    subtitleLabel.setBounds(36, 36, 460, 15);

    runButton.setBounds(left, 74, 70, 30);
    hostSyncButton.setBounds(100, 74, 100, 30);
    patternLabel.setBounds(214, 64, 84, 12);
    patternBox.setBounds(214, 78, 84, 28);
    lengthLabel.setBounds(306, 64, 104, 12);
    lengthBox.setBounds(306, 78, 104, 28);
    tempoLabel.setBounds(420, 64, 150, 12);
    tempoSlider.setBounds(420, 80, 170, 24);
    masterLabel.setBounds(602, 64, 130, 12);
    masterSlider.setBounds(602, 80, 140, 24);
    noteLabel.setBounds(754, 64, 120, 12);
    noteInputBox.setBounds(754, 78, 104, 28);
    velocityLabel.setBounds(866, 64, 100, 12);
    velocitySlider.setBounds(866, 80, 92, 24);
    clearButton.setBounds(getWidth() - 156, 78, 134, 28);

    trackLabel.setBounds(left, 122, 100, 12);
    selectedTrackBox.setBounds(left, 138, 96, 28);
    loadSampleButton.setBounds(126, 138, 118, 28);
    sampleNameLabel.setBounds(252, 138, 220, 28);
    sliceLabel.setBounds(482, 122, 100, 12);
    sliceBox.setBounds(482, 138, 92, 28);
    chopButton.setBounds(582, 138, 124, 28);
    waveform.setBounds(716, 126, juce::jmax(140, getWidth() - 738), 42);

    // The sample library panel sits in the band between the sample edit
    // controls and the tracker grid, which was empty.
    libraryLabel.setBounds(26, 452, juce::jmax(200, getWidth() - 460), 13);
    libraryFolderButton.setBounds(26, 468, 150, 26);
    libraryRefreshButton.setBounds(182, 468, 90, 26);
    saveChopsButton.setBounds(278, 468, 118, 26);
    libraryList.setBounds(406, 452, juce::jmax(160, getWidth() - 432), 46);

    const auto viewportX = 20;
    const auto viewportWidth = getWidth() - 40;
    const auto lineNumberWidth = 54;
    const auto trackWidth = (viewportWidth - lineNumberWidth) / FrankensteinAudioProcessor::channelCount;
    for (int track = 0; track < FrankensteinAudioProcessor::channelCount; ++track)
    {
        const auto index = static_cast<size_t>(track);
        const auto x = viewportX + lineNumberWidth + track * trackWidth;
        trackLabels[index].setBounds(x + 4, 190, 72, 13);
        trackMutes[index].setBounds(x + 3, 206, 27, 25);
        trackGains[index].setBounds(x + 32, 205, juce::jmax(40, trackWidth - 38), 24);
    }

    clipLabel.setBounds(left, 250, 120, 13);
    const auto clipWidth = 64;
    const auto clipGap = 8;
    for (int pattern = 0; pattern < FrankensteinAudioProcessor::patternCount; ++pattern)
        clipButtons[static_cast<size_t>(pattern)].setBounds(left + pattern * (clipWidth + clipGap), 266, clipWidth, 28);

    effectLabel.setBounds(left, 312, 120, 13);
    commandBox.setBounds(left, 328, 160, 28);
    commandValueXLabel.setBounds(190, 312, 100, 13);
    commandValueX.setBounds(190, 328, 150, 28);
    commandValueYLabel.setBounds(348, 312, 100, 13);
    commandValueY.setBounds(348, 328, 150, 28);
    updateCommandButton.setBounds(getWidth() - 216, 268, 172, 26);
    writeCommandButton.setBounds(getWidth() - 216, 302, 172, 26);

    copyLabel.setBounds(620, 312, 120, 13);
    copyFromBox.setBounds(620, 328, 70, 28);
    copyToBox.setBounds(702, 328, 70, 28);
    copyPatternButton.setBounds(784, 328, 90, 28);

    hotkeyLabel.setBounds(left, 340, juce::jmax(240, getWidth() - 66), 14);

    editSectionLabel.setBounds(26, 398, getWidth() - 56, 13);
    trimStartLabel.setBounds(26, 418, 170, 13);
    trimStartSlider.setBounds(26, 432, 260, 22);
    trimEndLabel.setBounds(300, 418, 170, 13);
    trimEndSlider.setBounds(300, 432, 260, 22);
    fadeInLabel.setBounds(26, 458, 170, 13);
    fadeInSlider.setBounds(26, 472, 260, 22);
    fadeOutLabel.setBounds(300, 458, 170, 13);
    fadeOutSlider.setBounds(300, 472, 260, 22);

    gainLabel.setBounds(574, 418, 120, 13);
    gainSlider.setBounds(574, 432, 180, 24);
    tuneLabel.setBounds(574, 458, 160, 13);
    tuneSemiSlider.setBounds(574, 472, 120, 24);
    tuneCentsSlider.setBounds(702, 472, 120, 24);

    normalizeButton.setBounds(838, 418, 110, 26);
    reverseSampleButton.setBounds(838, 448, 110, 26);
    clearTrimButton.setBounds(838, 478, 110, 26);
    loopButton.setBounds(838, 508, 130, 26);

    const auto gridTop = 502;
    trackerViewport.setBounds(viewportX, gridTop, viewportWidth, juce::jmax(160, getHeight() - gridTop - 32));

    footerLabel.setBounds(left, getHeight() - 24, getWidth() - 44, 18);
}

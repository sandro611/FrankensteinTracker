#include "FxPanel.h"

#include <utility>

namespace
{
//  The five compressor controls of a band, in the order they are laid out.
const FxPanel::ParamSpec kParams[5] = {
    { "THRESHOLD", -60.0, 0.0, 0.1, -20.0, -20.0, " dB" },
    { "RATIO", 1.0, 20.0, 0.1, 2.0, 4.0, " : 1" },
    { "ATTACK", 0.5, 300.0, 0.1, 10.0, 20.0, " ms" },
    { "RELEASE", 5.0, 2000.0, 1.0, 120.0, 200.0, " ms" },
    { "MAKEUP", -12.0, 24.0, 0.1, 0.0, 0.0, " dB" }
};

juce::String formatFreq(double f)
{
    if (f >= 1000.0)
        return juce::String(f / 1000.0, f >= 10000.0 ? 1 : 2) + " kHz";
    return juce::String(juce::roundToInt(f)) + " Hz";
}

void styleFxSlider(juce::Slider& slider)
{
    slider.setSliderStyle(juce::Slider::LinearHorizontal);
    slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    slider.setColour(juce::Slider::trackColourId, accent);
    slider.setColour(juce::Slider::thumbColourId, textColour);
    slider.setColour(juce::Slider::backgroundColourId, panelRaised);
}

void styleFxButton(juce::TextButton& button, bool toggles)
{
    button.setColour(juce::TextButton::buttonColourId, panelRaised);
    button.setColour(juce::TextButton::buttonOnColourId, accent.darker(0.45f));
    button.setColour(juce::TextButton::textColourOffId, toggles ? dimText : textColour);
    button.setColour(juce::TextButton::textColourOnId, textColour);
    button.setClickingTogglesState(toggles);
}

void styleFxLabel(juce::Label& label)
{
    label.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
    label.setColour(juce::Label::textColourId, dimText);
    label.setJustificationType(juce::Justification::centredLeft);
}
}

//==============================================================================
//  The EQ curve with a draggable point for each of the eight bands.
class FxPanel::EqGraph final : public juce::Component
{
public:
    explicit EqGraph(FxPanel& owner) : panel(owner) {}

    int selectedBand = 3;

    void paint(juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat();
        g.setColour(background);
        g.fillRoundedRectangle(area, 4.0f);
        g.setColour(lineColour);
        g.drawRoundedRectangle(area.reduced(0.5f), 4.0f, 1.0f);

        const auto plot = plotArea();
        const auto& settings = panel.current;

        // Level lines every 6 dB, frequency lines at the usual marks.
        g.setFont(juce::Font(juce::FontOptions(9.0f)));
        for (int db = -18; db <= 18; db += 6)
        {
            const auto y = gainToY(static_cast<float>(db));
            g.setColour(db == 0 ? lineColour.brighter(0.6f) : lineColour);
            g.drawHorizontalLine(static_cast<int>(y), plot.getX(), plot.getRight());
            g.setColour(dimText);
            g.drawText((db > 0 ? "+" : "") + juce::String(db), 2, static_cast<int>(y) - 6, 24, 12, juce::Justification::centredRight);
        }

        for (const float f : { 20.0f, 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f, 20000.0f })
        {
            const auto x = freqToX(f);
            g.setColour(lineColour);
            g.drawVerticalLine(static_cast<int>(x), plot.getY(), plot.getBottom());
            g.setColour(dimText);
            g.drawText(f >= 1000.0f ? juce::String(static_cast<int>(f / 1000.0f)) + "k" : juce::String(static_cast<int>(f)),
                       static_cast<int>(x) - 16, static_cast<int>(plot.getBottom()) + 2, 32, 12, juce::Justification::centred);
        }

        // The combined response of all bands: exactly what the filters do to the sound.
        const auto sampleRate = panel.sampleRate();
        juce::Path curve;
        auto first = true;
        for (float x = plot.getX(); x <= plot.getRight(); x += 2.0f)
        {
            const auto db = fx::eqResponseDb(settings, sampleRate, xToFreq(x));
            const auto y = gainToY(static_cast<float>(juce::jlimit(-fx::kMaxEqGain, fx::kMaxEqGain, static_cast<float>(db))));
            if (first)
                curve.startNewSubPath(x, y);
            else
                curve.lineTo(x, y);
            first = false;
        }

        juce::Path filled(curve);
        filled.lineTo(plot.getRight(), gainToY(0.0f));
        filled.lineTo(plot.getX(), gainToY(0.0f));
        filled.closeSubPath();
        g.setColour((settings.eqOn ? accent : dimText).withAlpha(0.16f));
        g.fillPath(filled);
        g.setColour(settings.eqOn ? accent : dimText);
        g.strokePath(curve, juce::PathStrokeType(2.0f));

        // The points.
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        for (int band = 0; band < fx::kEqBands; ++band)
        {
            const auto& b = settings.eq[static_cast<size_t>(band)];
            const auto centre = juce::Point<float>(freqToX(b.freq), gainToY(b.gain));
            const auto radius = band == selectedBand ? 10.0f : 8.0f;
            const auto active = std::fabs(b.gain) >= 0.05f;

            g.setColour(band == selectedBand ? accent : (active ? accent.darker(0.4f) : panelRaised));
            g.fillEllipse(centre.x - radius, centre.y - radius, radius * 2.0f, radius * 2.0f);
            g.setColour(band == selectedBand ? textColour : dimText);
            g.drawEllipse(centre.x - radius, centre.y - radius, radius * 2.0f, radius * 2.0f, 1.5f);
            g.setColour(band == selectedBand ? background : textColour);
            g.drawText(juce::String(band + 1), static_cast<int>(centre.x) - 10, static_cast<int>(centre.y) - 7, 20, 14, juce::Justification::centred);
        }
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
        const auto band = bandAt(event.position);
        if (band < 0)
            return;

        selectedBand = band;
        dragging = band;
        panel.refreshControls();
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& event) override
    {
        if (dragging < 0)
            return;

        auto& b = panel.current.eq[static_cast<size_t>(dragging)];

        // Shift moves only the gain, Ctrl only the frequency.
        if (!event.mods.isCtrlDown() && !event.mods.isCommandDown())
            b.gain = yToGain(event.position.y);
        if (!event.mods.isShiftDown())
            b.freq = xToFreq(event.position.x);

        panel.commit();
    }

    void mouseUp(const juce::MouseEvent&) override { dragging = -1; }

    void mouseDoubleClick(const juce::MouseEvent& event) override
    {
        const auto band = bandAt(event.position);
        if (band < 0)
            return;

        selectedBand = band;
        panel.current.eq[static_cast<size_t>(band)].gain = 0.0f;
        panel.commit();
    }

    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
    {
        auto band = bandAt(event.position);
        if (band < 0)
            band = selectedBand;

        selectedBand = band;
        auto& b = panel.current.eq[static_cast<size_t>(band)];
        b.q *= wheel.deltaY > 0.0f ? 1.12f : 1.0f / 1.12f;
        panel.commit();
    }

private:
    juce::Rectangle<float> plotArea() const
    {
        return getLocalBounds().toFloat().reduced(6.0f).withTrimmedLeft(26.0f).withTrimmedBottom(12.0f);
    }

    float freqToX(float f) const
    {
        const auto plot = plotArea();
        const auto position = std::log10(juce::jlimit(fx::kMinFreq, fx::kMaxFreq, f) / fx::kMinFreq) / 3.0f;   // 20 Hz to 20 kHz is three decades
        return plot.getX() + position * plot.getWidth();
    }

    float xToFreq(float x) const
    {
        const auto plot = plotArea();
        const auto position = juce::jlimit(0.0f, 1.0f, (x - plot.getX()) / juce::jmax(1.0f, plot.getWidth()));
        return fx::kMinFreq * std::pow(10.0f, position * 3.0f);
    }

    float gainToY(float gain) const
    {
        const auto plot = plotArea();
        return plot.getBottom() - (gain + fx::kMaxEqGain) / (2.0f * fx::kMaxEqGain) * plot.getHeight();
    }

    float yToGain(float y) const
    {
        const auto plot = plotArea();
        return juce::jlimit(-fx::kMaxEqGain, fx::kMaxEqGain,
                            (plot.getBottom() - y) / juce::jmax(1.0f, plot.getHeight()) * 2.0f * fx::kMaxEqGain - fx::kMaxEqGain);
    }

    int bandAt(juce::Point<float> point) const
    {
        auto best = -1;
        auto bestDistance = 14.0f;
        for (int band = 0; band < fx::kEqBands; ++band)
        {
            const auto& b = panel.current.eq[static_cast<size_t>(band)];
            const auto distance = point.getDistanceFrom({ freqToX(b.freq), gainToY(b.gain) });
            if (distance < bestDistance)
            {
                bestDistance = distance;
                best = band;
            }
        }
        return best;
    }

    FxPanel& panel;
    int dragging = -1;
};

//==============================================================================
FxPanel::FxPanel(FrankensteinAudioProcessor& processorToUse) : processor(processorToUse)
{
    graph = std::make_unique<EqGraph>(*this);
    addAndMakeVisible(*graph);

    for (int i = 1; i <= FrankensteinAudioProcessor::channelCount; ++i)
        trackBox.addItem("Track " + juce::String(i), i);
    trackBox.setColour(juce::ComboBox::backgroundColourId, panelRaised);
    trackBox.setColour(juce::ComboBox::textColourId, textColour);
    trackBox.setColour(juce::ComboBox::outlineColourId, lineColour);
    trackBox.setColour(juce::ComboBox::arrowColourId, accent);
    trackBox.setColour(juce::PopupMenu::backgroundColourId, panel);
    trackBox.setColour(juce::PopupMenu::textColourId, textColour);
    trackBox.setColour(juce::PopupMenu::highlightedBackgroundColourId, accent.darker(0.65f));
    trackBox.setTooltip("Every track has its own EQ and compressor. This is the track being edited");
    trackBox.onChange = [this]
    {
        if (updating)
            return;
        setTrack(trackBox.getSelectedId() - 1);
        if (onTrackChanged)
            onTrackChanged(track);
    };
    addAndMakeVisible(trackBox);

    for (auto* button : { &eqOnButton, &compOnButton })
    {
        styleFxButton(*button, true);
        addAndMakeVisible(*button);
    }
    for (auto* button : { &resetEqButton, &resetCompButton, &closeButton })
    {
        styleFxButton(*button, false);
        addAndMakeVisible(*button);
    }

    eqOnButton.onClick = [this] { if (!updating) { current.eqOn = eqOnButton.getToggleState(); commit(); } };
    compOnButton.onClick = [this] { if (!updating) { current.compOn = compOnButton.getToggleState(); commit(); } };
    resetEqButton.onClick = [this] { current.resetEq(); commit(); };
    resetCompButton.onClick = [this] { current.resetComp(); commit(); };
    closeButton.onClick = [this] { if (onClose) onClose(); };

    // The selected EQ point's own controls, for exact values.
    for (auto* label : { &bandLabel, &freqLabel, &gainLabel, &qLabel })
    {
        styleFxLabel(*label);
        addAndMakeVisible(*label);
    }

    freqSlider.setRange(fx::kMinFreq, fx::kMaxFreq, 1.0);
    freqSlider.setSkewFactorFromMidPoint(1000.0);
    gainSlider.setRange(-fx::kMaxEqGain, fx::kMaxEqGain, 0.1);
    qSlider.setRange(0.2, 10.0, 0.01);
    qSlider.setSkewFactorFromMidPoint(1.0);
    gainSlider.setDoubleClickReturnValue(true, 0.0);
    qSlider.setDoubleClickReturnValue(true, 1.0);
    freqSlider.setDoubleClickReturnValue(true, 1000.0);

    for (auto* slider : { &freqSlider, &gainSlider, &qSlider })
    {
        styleFxSlider(*slider);
        addAndMakeVisible(*slider);
    }

    freqSlider.onValueChange = [this] { if (!updating) { current.eq[static_cast<size_t>(graph->selectedBand)].freq = static_cast<float>(freqSlider.getValue()); commit(false); } };
    gainSlider.onValueChange = [this] { if (!updating) { current.eq[static_cast<size_t>(graph->selectedBand)].gain = static_cast<float>(gainSlider.getValue()); commit(false); } };
    qSlider.onValueChange = [this] { if (!updating) { current.eq[static_cast<size_t>(graph->selectedBand)].q = static_cast<float>(qSlider.getValue()); commit(false); } };

    // Crossover points between the compressor's bands.
    for (size_t i = 0; i < crossoverSliders.size(); ++i)
    {
        styleFxLabel(crossoverLabels[i]);
        addAndMakeVisible(crossoverLabels[i]);
        crossoverSliders[i].setRange(40.0, 18000.0, 1.0);
        crossoverSliders[i].setSkewFactorFromMidPoint(1000.0);
        crossoverSliders[i].setDoubleClickReturnValue(true, i == 0 ? 120.0 : (i == 1 ? 1000.0 : 6000.0));
        styleFxSlider(crossoverSliders[i]);
        addAndMakeVisible(crossoverSliders[i]);
        crossoverSliders[i].onValueChange = [this, i]
        {
            if (updating)
                return;
            current.crossover[i] = static_cast<float>(crossoverSliders[i].getValue());
            commit();      // keeping the crossovers in order can move the others
        };
    }

    // Four compressor bands, five controls each.
    for (size_t band = 0; band < fx::kCompBands; ++band)
    {
        for (size_t param = 0; param < paramsPerBand; ++param)
        {
            const auto& spec = kParams[param];
            auto& slider = compSliders[band][param];
            slider.setRange(spec.minimum, spec.maximum, spec.step);
            if (spec.skewMidPoint > spec.minimum && spec.skewMidPoint < spec.maximum)
                slider.setSkewFactorFromMidPoint(spec.skewMidPoint);
            slider.setDoubleClickReturnValue(true, spec.defaultValue);
            styleFxSlider(slider);
            addAndMakeVisible(slider);

            styleFxLabel(compLabels[band][param]);
            addAndMakeVisible(compLabels[band][param]);

            slider.onValueChange = [this, band, param]
            {
                if (updating)
                    return;
                auto& b = current.comp[band];
                const auto value = static_cast<float>(compSliders[band][param].getValue());
                switch (param)
                {
                    case 0: b.threshold = value; break;
                    case 1: b.ratio = value; break;
                    case 2: b.attack = value; break;
                    case 3: b.release = value; break;
                    default: b.makeup = value; break;
                }
                commit(false);
            };
        }

        bypassButtons[band].setButtonText("BYPASS");
        styleFxButton(bypassButtons[band], true);
        addAndMakeVisible(bypassButtons[band]);
        bypassButtons[band].onClick = [this, band]
        {
            if (updating)
                return;
            current.comp[band].bypass = bypassButtons[band].getToggleState();
            commit(false);
        };
    }

    setTrack(0);
}

FxPanel::~FxPanel()
{
    stopTimer();
}

void FxPanel::visibilityChanged()
{
    if (isVisible())
        startTimerHz(20);
    else
        stopTimer();
}

void FxPanel::setTrack(int newTrack)
{
    track = juce::jlimit(0, FrankensteinAudioProcessor::channelCount - 1, newTrack);
    current = processor.getTrackFx(track);
    shownReduction.fill(0.0f);
    refreshControls();
}

void FxPanel::commit(bool refresh)
{
    current.sanitize();
    processor.setTrackFx(track, current);
    if (refresh)
        refreshControls();
    else
        refreshLabels();
    graph->repaint();
}

juce::String FxPanel::bandName(int band) const
{
    const auto& x = current.crossover;
    switch (band)
    {
        case 0:  return "LOW   below " + formatFreq(x[0]);
        case 1:  return "LOW MID   " + formatFreq(x[0]) + " - " + formatFreq(x[1]);
        case 2:  return "HIGH MID   " + formatFreq(x[1]) + " - " + formatFreq(x[2]);
        default: return "HIGH   above " + formatFreq(x[2]);
    }
}

void FxPanel::refreshControls()
{
    updating = true;

    trackBox.setSelectedId(track + 1, juce::dontSendNotification);
    eqOnButton.setToggleState(current.eqOn, juce::dontSendNotification);
    compOnButton.setToggleState(current.compOn, juce::dontSendNotification);

    const auto& band = current.eq[static_cast<size_t>(graph->selectedBand)];
    freqSlider.setValue(band.freq, juce::dontSendNotification);
    gainSlider.setValue(band.gain, juce::dontSendNotification);
    qSlider.setValue(band.q, juce::dontSendNotification);

    for (size_t i = 0; i < crossoverSliders.size(); ++i)
        crossoverSliders[i].setValue(current.crossover[i], juce::dontSendNotification);

    for (size_t i = 0; i < fx::kCompBands; ++i)
    {
        const auto& b = current.comp[i];
        compSliders[i][0].setValue(b.threshold, juce::dontSendNotification);
        compSliders[i][1].setValue(b.ratio, juce::dontSendNotification);
        compSliders[i][2].setValue(b.attack, juce::dontSendNotification);
        compSliders[i][3].setValue(b.release, juce::dontSendNotification);
        compSliders[i][4].setValue(b.makeup, juce::dontSendNotification);
        bypassButtons[i].setToggleState(b.bypass, juce::dontSendNotification);
    }

    updating = false;
    refreshLabels();
    repaint();
}

void FxPanel::refreshLabels()
{
    const auto selected = graph->selectedBand;
    const auto& band = current.eq[static_cast<size_t>(selected)];
    const char* type = fx::eqBandType(selected) == fx::BandType::LowShelf ? "LOW SHELF"
                       : fx::eqBandType(selected) == fx::BandType::HighShelf ? "HIGH SHELF" : "BELL";

    bandLabel.setText("POINT " + juce::String(selected + 1) + "   " + type, juce::dontSendNotification);
    freqLabel.setText("FREQUENCY   " + formatFreq(band.freq), juce::dontSendNotification);
    gainLabel.setText("GAIN   " + juce::String(band.gain, 1) + " dB", juce::dontSendNotification);
    qLabel.setText("WIDTH (Q)   " + juce::String(band.q, 2), juce::dontSendNotification);

    for (size_t i = 0; i < crossoverLabels.size(); ++i)
        crossoverLabels[i].setText("CROSSOVER " + juce::String(i + 1) + "   " + formatFreq(current.crossover[i]), juce::dontSendNotification);

    for (size_t i = 0; i < fx::kCompBands; ++i)
        for (size_t p = 0; p < paramsPerBand; ++p)
        {
            const auto value = compSliders[i][p].getValue();
            compLabels[i][p].setText(juce::String(kParams[p].name) + "   " + juce::String(value, p == 3 ? 0 : 1) + kParams[p].suffix,
                                     juce::dontSendNotification);
        }

    // Names of the bands follow the crossovers.
    repaint(bandHeaders[0].getUnion(bandHeaders[3]));
}

void FxPanel::timerCallback()
{
    for (int band = 0; band < fx::kCompBands; ++band)
    {
        const auto reduction = current.compOn && !current.comp[static_cast<size_t>(band)].bypass
                                   ? processor.getGainReduction(track, band) : 0.0f;
        auto& shown = shownReduction[static_cast<size_t>(band)];
        if (std::fabs(reduction - shown) > 0.15f)
        {
            shown = reduction;
            repaint(bandHeaders[static_cast<size_t>(band)]);
        }
    }
}

double FxPanel::sampleRate() const
{
    const auto rate = processor.getSampleRate();
    return rate > 0.0 ? rate : 44100.0;
}

void FxPanel::paint(juce::Graphics& g)
{
    const auto area = getLocalBounds().toFloat();
    g.setColour(panel);
    g.fillRoundedRectangle(area, 6.0f);
    g.setColour(lineColour.brighter(0.3f));
    g.drawRoundedRectangle(area.reduced(0.5f), 6.0f, 1.0f);

    g.setColour(accent);
    g.setFont(juce::Font(juce::FontOptions(15.0f, juce::Font::bold)));
    g.drawText("TRACK FX", 16, 10, 100, 28, juce::Justification::centredLeft);

    g.setColour(dimText);
    g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
    g.drawText("GRAPHIC EQ   -   drag a point (Shift: gain only, Ctrl: frequency only), wheel changes its width, double-click resets it",
               eqTitleArea, juce::Justification::centredLeft);
    g.drawText("MULTIBAND COMPRESSOR   -   the bar in each band shows how much it is turning the level down",
               compTitleArea, juce::Justification::centredLeft);

    for (size_t i = 0; i < fx::kCompBands; ++i)
    {
        const auto header = bandHeaders[i].toFloat();
        g.setColour(background.withAlpha(0.7f));
        g.fillRoundedRectangle(header, 3.0f);

        g.setColour(trackColours[i * 2]);
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.drawText(bandName(static_cast<int>(i)), bandHeaders[i].reduced(6, 0).withTrimmedBottom(10), juce::Justification::centredLeft, true);

        // Gain reduction: the bar grows from the left, full width at 18 dB.
        const auto meter = bandHeaders[i].toFloat().reduced(6.0f, 0.0f).removeFromBottom(8.0f).reduced(0.0f, 1.0f);
        g.setColour(lineColour);
        g.fillRoundedRectangle(meter, 2.0f);
        g.setColour(shownReduction[i] > 12.0f ? commandColour : accent);
        g.fillRoundedRectangle(meter.withWidth(meter.getWidth() * juce::jlimit(0.0f, 1.0f, shownReduction[i] / 18.0f)), 2.0f);
    }
}

void FxPanel::resized()
{
    auto bounds = getLocalBounds().reduced(14, 10);

    auto top = bounds.removeFromTop(28);
    top.removeFromLeft(104);
    trackBox.setBounds(top.removeFromLeft(110));
    top.removeFromLeft(12);
    eqOnButton.setBounds(top.removeFromLeft(84));
    top.removeFromLeft(8);
    compOnButton.setBounds(top.removeFromLeft(140));
    top.removeFromLeft(8);
    resetEqButton.setBounds(top.removeFromLeft(100));
    top.removeFromLeft(8);
    resetCompButton.setBounds(top.removeFromLeft(150));
    closeButton.setBounds(top.removeFromRight(84));

    bounds.removeFromTop(10);
    eqTitleArea = bounds.removeFromTop(16);

    constexpr int compBlock = 330;
    constexpr int bandRow = 40;
    const auto graphHeight = juce::jlimit(110, 360, bounds.getHeight() - compBlock - bandRow - 16);
    graph->setBounds(bounds.removeFromTop(graphHeight));
    bounds.removeFromTop(6);

    // The selected point: a label above each slider.
    auto row = bounds.removeFromTop(bandRow);
    auto left = row.removeFromLeft(150);
    bandLabel.setBounds(left.removeFromBottom(24));
    const auto sliderWidth = (row.getWidth() - 24) / 3;
    for (const auto& pair : { std::make_pair(&freqLabel, &freqSlider), std::make_pair(&gainLabel, &gainSlider), std::make_pair(&qLabel, &qSlider) })
    {
        auto cell = row.removeFromLeft(sliderWidth);
        row.removeFromLeft(12);
        pair.first->setBounds(cell.removeFromTop(14));
        pair.second->setBounds(cell.removeFromTop(24));
    }

    bounds.removeFromTop(10);
    compTitleArea = bounds.removeFromTop(16);

    auto crossoverRow = bounds.removeFromTop(38);
    const auto crossoverWidth = (crossoverRow.getWidth() - 24) / 3;
    for (size_t i = 0; i < crossoverSliders.size(); ++i)
    {
        auto cell = crossoverRow.removeFromLeft(crossoverWidth);
        crossoverRow.removeFromLeft(12);
        crossoverLabels[i].setBounds(cell.removeFromTop(14));
        crossoverSliders[i].setBounds(cell.removeFromTop(22));
    }

    bounds.removeFromTop(6);
    const auto columnWidth = (bounds.getWidth() - 3 * 12) / fx::kCompBands;
    for (size_t band = 0; band < fx::kCompBands; ++band)
    {
        auto column = bounds.removeFromLeft(columnWidth);
        bounds.removeFromLeft(12);

        bandHeaders[band] = column.removeFromTop(32);
        column.removeFromTop(6);

        for (size_t param = 0; param < paramsPerBand; ++param)
        {
            compLabels[band][param].setBounds(column.removeFromTop(13));
            compSliders[band][param].setBounds(column.removeFromTop(20));
            column.removeFromTop(7);
        }
        bypassButtons[band].setBounds(column.removeFromTop(24));
    }
}

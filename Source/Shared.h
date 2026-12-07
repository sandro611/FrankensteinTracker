#pragma once

#include <JuceHeader.h>
#include <array>

//  ---- Colours ------------------------------------------------------------------------
//
//  The interface is drawn from one orange palette (the "base"). A colour theme
//  does not use a second palette: it moves every colour's hue to the theme's and
//  scales its saturation, so the dark panels pick up the theme's undertone and
//  the accents take its colour. The names below are variables, not constants, so
//  the theme can change while the window is open.

struct ColourTheme
{
    const char* name;
    float hue;          // 0..1 around the colour wheel
    float saturation;   // multiplier on every colour's saturation
};

inline const std::array<ColourTheme, 6> colourThemes { {
    { "Yellow", 0.145f, 1.00f },
    { "Blue",   0.585f, 0.95f },
    { "Red",    0.000f, 1.05f },
    { "Green",  0.350f, 0.85f },
    { "Orange", 0.0766f, 1.00f },     // the base palette itself
    { "White",  0.080f, 0.06f }
} };

inline constexpr int baseColourTheme = 4;   // Orange

inline const juce::Colour baseBackground    = juce::Colour::fromRGB(12, 10, 9);
inline const juce::Colour basePanel         = juce::Colour::fromRGB(20, 17, 14);
inline const juce::Colour basePanelRaised   = juce::Colour::fromRGB(28, 24, 20);
inline const juce::Colour baseLineColour    = juce::Colour::fromRGB(40, 35, 30);
inline const juce::Colour baseTextColour    = juce::Colour::fromRGB(214, 205, 196);
inline const juce::Colour baseDimText       = juce::Colour::fromRGB(116, 105, 94);
inline const juce::Colour baseAccent        = juce::Colour::fromRGB(236, 146, 62);   // the main orange
inline const juce::Colour baseWarnColour    = juce::Colour::fromRGB(240, 190, 90);   // amber, for trim handles
inline const juce::Colour baseCommandColour = juce::Colour::fromRGB(224, 122, 96);   // warmer red-orange

// Eight track colours, all close together, so the panel reads as one instrument
// rather than a rainbow.
inline const std::array<juce::Colour, 8> baseTrackColours {
    juce::Colour::fromRGB(236, 146, 62),  juce::Colour::fromRGB(228, 122, 74),
    juce::Colour::fromRGB(244, 176, 88),  juce::Colour::fromRGB(214, 108, 66),
    juce::Colour::fromRGB(250, 196, 118), juce::Colour::fromRGB(222, 136, 84),
    juce::Colour::fromRGB(238, 162, 70),  juce::Colour::fromRGB(206, 116, 92)
};

//  The colours the interface actually paints with. applyColourTheme() fills them in.
inline juce::Colour background    = baseBackground;
inline juce::Colour panel         = basePanel;
inline juce::Colour panelRaised   = basePanelRaised;
inline juce::Colour lineColour    = baseLineColour;
inline juce::Colour textColour    = baseTextColour;
inline juce::Colour dimText       = baseDimText;
inline juce::Colour accent        = baseAccent;
inline juce::Colour warnColour    = baseWarnColour;
inline juce::Colour commandColour = baseCommandColour;
inline std::array<juce::Colour, 8> trackColours = baseTrackColours;

inline int currentColourTheme = baseColourTheme;

//  A base-palette colour as it looks in a theme.
inline juce::Colour retint(juce::Colour base, int theme)
{
    const auto& t = colourThemes[static_cast<size_t>(juce::jlimit(0, static_cast<int>(colourThemes.size()) - 1, theme))];

    float h = 0.0f, s = 0.0f, b = 0.0f;
    base.getHSB(h, s, b);

    h = std::fmod(h + (t.hue - baseAccent.getHue()) + 1.0f, 1.0f);
    s = juce::jlimit(0.0f, 1.0f, s * t.saturation);
    return juce::Colour::fromHSV(h, s, b, base.getFloatAlpha());
}

inline void applyColourTheme(int theme)
{
    currentColourTheme = juce::jlimit(0, static_cast<int>(colourThemes.size()) - 1, theme);

    background    = retint(baseBackground, currentColourTheme);
    panel         = retint(basePanel, currentColourTheme);
    panelRaised   = retint(basePanelRaised, currentColourTheme);
    lineColour    = retint(baseLineColour, currentColourTheme);
    textColour    = retint(baseTextColour, currentColourTheme);
    dimText       = retint(baseDimText, currentColourTheme);
    accent        = retint(baseAccent, currentColourTheme);
    warnColour    = retint(baseWarnColour, currentColourTheme);
    commandColour = retint(baseCommandColour, currentColourTheme);

    for (size_t i = 0; i < trackColours.size(); ++i)
        trackColours[i] = retint(baseTrackColours[i], currentColourTheme);
}

//  The chosen theme is a user preference, kept beside the library folder setting
//  rather than in the project.
inline juce::File colourThemeFile()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
             .getChildFile("FrankensteinTracker")
             .getChildFile("theme.txt");
}

inline void loadSavedColourTheme()
{
    const auto file = colourThemeFile();
    if (!file.existsAsFile())
        return;

    const auto name = file.loadFileAsString().trim();
    for (size_t i = 0; i < colourThemes.size(); ++i)
        if (name.equalsIgnoreCase(colourThemes[i].name))
            applyColourTheme(static_cast<int>(i));
}

inline void saveColourTheme()
{
    const auto file = colourThemeFile();
    file.getParentDirectory().createDirectory();
    file.replaceWithText(colourThemes[static_cast<size_t>(currentColourTheme)].name);
}

inline juce::String hexByte(int value)
{
    return juce::String::toHexString(juce::jlimit(0, 255, value)).toUpperCase().paddedLeft('0', 2);
}

inline juce::String formatSeconds(int frames, double sampleRate)
{
    if (sampleRate <= 0.0)
        return juce::String(frames) + " fr";
    return juce::String(static_cast<double>(frames) / sampleRate, 3) + " s";
}

#pragma once

#include <JuceHeader.h>
#include <array>

inline const auto background = juce::Colour::fromRGB(12, 10, 9);
inline const auto panel      = juce::Colour::fromRGB(20, 17, 14);
inline const auto panelRaised= juce::Colour::fromRGB(28, 24, 20);
inline const auto lineColour = juce::Colour::fromRGB(40, 35, 30);
inline const auto textColour = juce::Colour::fromRGB(214, 205, 196);
inline const auto dimText    = juce::Colour::fromRGB(116, 105, 94);
inline const auto accent     = juce::Colour::fromRGB(236, 146, 62);   // the main orange
inline const auto warnColour = juce::Colour::fromRGB(240, 190, 90);   // amber, for trim handles
inline const auto commandColour = juce::Colour::fromRGB(224, 122, 96); // warmer red-orange

// Eight track colours, all within the orange-to-amber range, so the panel reads
// as one instrument rather than a rainbow.
inline const std::array<juce::Colour, 8> trackColours {
    juce::Colour::fromRGB(236, 146, 62),  juce::Colour::fromRGB(228, 122, 74),
    juce::Colour::fromRGB(244, 176, 88),  juce::Colour::fromRGB(214, 108, 66),
    juce::Colour::fromRGB(250, 196, 118), juce::Colour::fromRGB(222, 136, 84),
    juce::Colour::fromRGB(238, 162, 70),  juce::Colour::fromRGB(206, 116, 92)
};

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

#pragma once

#include <JuceHeader.h>
#include <array>

inline const auto background = juce::Colour::fromRGB(9, 10, 12);
inline const auto panel      = juce::Colour::fromRGB(15, 17, 20);
inline const auto panelRaised= juce::Colour::fromRGB(22, 25, 29);
inline const auto lineColour = juce::Colour::fromRGB(33, 38, 44);
inline const auto textColour = juce::Colour::fromRGB(196, 204, 212);
inline const auto dimText    = juce::Colour::fromRGB(96, 106, 116);
inline const auto accent     = juce::Colour::fromRGB(126, 214, 178);
inline const auto warnColour = juce::Colour::fromRGB(214, 168, 106);
inline const auto commandColour = juce::Colour::fromRGB(176, 143, 208);

inline const std::array<juce::Colour, 8> trackColours {
    juce::Colour::fromRGB(126, 214, 178), juce::Colour::fromRGB(122, 168, 208),
    juce::Colour::fromRGB(208, 172, 122), juce::Colour::fromRGB(176, 152, 208),
    juce::Colour::fromRGB(208, 138, 152), juce::Colour::fromRGB(122, 190, 188),
    juce::Colour::fromRGB(206, 186, 132), juce::Colour::fromRGB(154, 172, 208)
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

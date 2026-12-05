cmake_minimum_required(VERSION 3.22)

project(FrankensteinTracker VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 9.0.6
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(FrankensteinTracker
    COMPANY_NAME "Open Audio"
    BUNDLE_ID "com.openaudio.frankensteintracker"
    PLUGIN_MANUFACTURER_CODE FrkT
    PLUGIN_CODE Fnk1
    PRODUCT_NAME "FrankensteinTracker"
    DESCRIPTION "Eight-track vertical sample tracker instrument"
    FORMATS VST3
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT TRUE
    COPY_PLUGIN_AFTER_BUILD FALSE
    VST3_CATEGORIES Instrument Synth
    VST3_AUTO_MANIFEST TRUE)

target_sources(FrankensteinTracker PRIVATE
    Source/Processor.cpp
    Source/Processor.h
    Source/Editor.cpp
    Source/Editor.h)

target_compile_definitions(FrankensteinTracker PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(FrankensteinTracker PRIVATE
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_gui_extra
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)

juce_generate_juce_header(FrankensteinTracker)

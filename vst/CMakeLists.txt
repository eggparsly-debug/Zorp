cmake_minimum_required(VERSION 3.22)
project(Zorp VERSION 0.1.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# JUCE is fetched at configure time (no submodule needed)
include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.4
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(Zorp
    COMPANY_NAME "eggparsly"
    PLUGIN_MANUFACTURER_CODE Eggp
    PLUGIN_CODE Zorp
    FORMATS VST3 Standalone
    PRODUCT_NAME "Zorp"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    NEEDS_WEB_BROWSER TRUE
    NEEDS_WEBVIEW2 TRUE
    COPY_PLUGIN_AFTER_BUILD FALSE
    VST3_CATEGORIES Instrument Synth)

target_sources(Zorp PRIVATE
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp)

target_include_directories(Zorp PRIVATE Source)

# the editor is the prototype page itself (built by prototype/tools/build.py)
juce_add_binary_data(ZorpWeb SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../prototype/zorp_plugin.html)
set_target_properties(ZorpWeb PROPERTIES POSITION_INDEPENDENT_CODE TRUE)

target_compile_definitions(Zorp PUBLIC
    JUCE_WEB_BROWSER=1
    JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)

target_link_libraries(Zorp
    PRIVATE ZorpWeb juce::juce_audio_utils juce::juce_gui_extra
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

# end-to-end test of the plugin processor without a DAW (cmake -DZORP_HOST_TEST=ON)
option(ZORP_HOST_TEST "build the processor round-trip test" OFF)
if(ZORP_HOST_TEST)
    juce_add_console_app(ZorpHostTest PRODUCT_NAME "ZorpHostTest" NEEDS_WEB_BROWSER TRUE)
    target_sources(ZorpHostTest PRIVATE tests/host_test.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp)
    target_include_directories(ZorpHostTest PRIVATE Source)
    target_compile_definitions(ZorpHostTest PRIVATE JUCE_WEB_BROWSER=1 JUCE_USE_CURL=0)
    target_link_libraries(ZorpHostTest PRIVATE ZorpWeb juce::juce_audio_utils juce::juce_gui_extra)
endif()

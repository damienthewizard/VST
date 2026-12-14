cmake_minimum_required(VERSION 3.22)
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "" FORCE)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "" FORCE)
project(Troceador VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(Troceador
    PRODUCT_NAME "Troceador" COMPANY_NAME "Troceador"
    PLUGIN_MANUFACTURER_CODE Troc PLUGIN_CODE Trc1
    IS_SYNTH TRUE NEEDS_MIDI_INPUT TRUE FORMATS VST3)
target_sources(Troceador PRIVATE Plugin.cpp)
target_compile_definitions(Troceador PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_USE_MP3AUDIOFORMAT=1)
target_link_libraries(Troceador PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags)

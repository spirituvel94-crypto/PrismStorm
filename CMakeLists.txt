cmake_minimum_required(VERSION 3.22)
project(PrismStorm VERSION 1.0.0)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW ON)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(PrismStorm
  PRODUCT_NAME "Prism Storm"
  COMPANY_NAME "Prism Audio"
  PLUGIN_MANUFACTURER_CODE Prsm
  PLUGIN_CODE Pstm
  FORMATS VST3 Standalone
  IS_SYNTH FALSE
  NEEDS_MIDI_INPUT FALSE
  VST3_CATEGORIES Fx)
target_sources(PrismStorm PRIVATE Source/Plugin.cpp)
target_compile_definitions(PrismStorm PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(PrismStorm PRIVATE juce::juce_audio_utils
  PUBLIC juce::juce_recommended_config_flags)

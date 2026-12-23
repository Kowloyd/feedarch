# The plugin. Everything that knows about JUCE stays in this folder.
if(NOT CMAKE_OBJCXX_COMPILER AND APPLE)
  enable_language(OBJCXX)
endif()
enable_language(C)

set(FEEDARCH_JUCE_DIR "" CACHE PATH "Local copy of JUCE; empty = download the pinned version")
if(FEEDARCH_JUCE_DIR)
  add_subdirectory("${FEEDARCH_JUCE_DIR}" "${CMAKE_BINARY_DIR}/juce" EXCLUDE_FROM_ALL)
else()
  include(FetchContent)
  FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.10 GIT_SHALLOW ON)
  FetchContent_MakeAvailable(JUCE)
endif()

if(APPLE)
  set(formats AU VST3 Standalone)
elseif(WIN32)
  set(formats VST3 Standalone)
else()
  set(formats VST3)
endif()

# Manufacturer code, plugin code and AU type are permanent: projects find the plugin by them.
juce_add_plugin(FEEDARCH
  COMPANY_NAME "FEEDARCH"
  BUNDLE_ID com.feedarch.feedarch
  PLUGIN_MANUFACTURER_CODE Fdar
  PLUGIN_CODE Fa08
  FORMATS ${formats}
  PRODUCT_NAME "FEEDARCH"
  IS_SYNTH FALSE
  NEEDS_MIDI_INPUT FALSE
  NEEDS_MIDI_OUTPUT FALSE
  AU_MAIN_TYPE kAudioUnitType_Effect
  VST3_CATEGORIES Fx Delay
  MICROPHONE_PERMISSION_ENABLED TRUE
  MICROPHONE_PERMISSION_TEXT "FEEDARCH processes the sound of the chosen audio input."
  COPY_PLUGIN_AFTER_BUILD FALSE)

target_sources(FEEDARCH PRIVATE PluginProcessor.cpp PluginEditor.cpp)
target_compile_features(FEEDARCH PUBLIC cxx_std_20) # the wrappers too, or class layouts could differ
target_compile_definitions(FEEDARCH PUBLIC
  JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_DISPLAY_SPLASH_SCREEN=0
  JUCE_USE_XRANDR=0 JUCE_USE_XINERAMA=0 JUCE_USE_XCURSOR=0)
target_link_libraries(FEEDARCH
  PRIVATE feedarch::core juce::juce_audio_utils
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)
if(NOT MSVC)
  set_source_files_properties(PluginProcessor.cpp PluginEditor.cpp PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wshadow")
endif()

if(FEEDARCH_BUILD_TESTS)
  juce_add_console_app(feedarch_host_test PRODUCT_NAME "feedarch_host_test")
  target_sources(feedarch_host_test PRIVATE HostTest.cpp PluginProcessor.cpp PluginEditor.cpp)
  target_compile_features(feedarch_host_test PRIVATE cxx_std_20)
  target_compile_definitions(feedarch_host_test PRIVATE
    JUCE_MODAL_LOOPS_PERMITTED=1 JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_AU=1 JucePlugin_Name="FEEDARCH"
    JUCE_USE_XRANDR=0 JUCE_USE_XINERAMA=0 JUCE_USE_XCURSOR=0)
  target_link_libraries(feedarch_host_test PRIVATE feedarch::core juce::juce_audio_utils juce::juce_audio_processors juce::juce_recommended_config_flags)
  add_dependencies(feedarch_host_test FEEDARCH_VST3)
  get_target_property(vst3 FEEDARCH_VST3 JUCE_PLUGIN_ARTEFACT_FILE)
  add_test(NAME plugin COMMAND feedarch_host_test "${vst3}")
endif()

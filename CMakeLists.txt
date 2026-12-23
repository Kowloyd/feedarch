cmake_minimum_required(VERSION 3.22)
project(FEEDARCH VERSION 0.10.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(FEEDARCH_BUILD_TESTS "Build the DSP tests" ON)
option(FEEDARCH_BUILD_TOOLS "Build the offline renderer" ON)
option(FEEDARCH_BUILD_PLUGIN "Build the plugin (needs JUCE)" OFF)
set(FEEDARCH_SANITIZE "" CACHE STRING "Sanitizers, e.g. address,undefined or thread")

find_package(Threads REQUIRED) # for the thread that writes recordings

# The core links nothing but the C++ standard library. Keep it that way.
add_library(feedarch_core STATIC core/src/FeedbackLine.cpp core/src/FeedbackMatrix.cpp
            core/src/FilterProcessor.cpp core/src/SaturationProcessor.cpp core/src/ResonanceProcessor.cpp
            core/src/ReadHeads.cpp core/src/SpectralProcessor.cpp core/src/SpaceProcessor.cpp core/src/MasterProcessor.cpp
            core/src/ModulationEngine.cpp core/src/SoundSculptor.cpp core/src/EvolutionEngine.cpp core/src/ControlEngine.cpp
            core/src/MemoryEngine.cpp
            core/src/RandomizeEngine.cpp core/src/MutateEngine.cpp core/src/Audition.cpp
            core/src/SceneManager.cpp core/src/SoundCaptureEngine.cpp core/src/AudioEngine.cpp)
add_library(feedarch::core ALIAS feedarch_core)
target_include_directories(feedarch_core PUBLIC core/include)
target_link_libraries(feedarch_core PUBLIC Threads::Threads)
target_compile_features(feedarch_core PUBLIC cxx_std_20)
set_target_properties(feedarch_core PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

# Never enable fast-math: it breaks NaN handling and the exact-sum limiter.
if(MSVC)
  target_compile_options(feedarch_core PRIVATE /W4 /fp:precise)
else()
  target_compile_options(feedarch_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
endif()
if(FEEDARCH_SANITIZE)
  target_compile_options(feedarch_core PUBLIC -fsanitize=${FEEDARCH_SANITIZE} -fno-omit-frame-pointer -g)
  target_link_options(feedarch_core PUBLIC -fsanitize=${FEEDARCH_SANITIZE})
endif()

if(FEEDARCH_BUILD_TOOLS)
  add_executable(feedarch_render tools/render.cpp)
  target_link_libraries(feedarch_render PRIVATE feedarch::core)
  add_executable(feedarch_demo tools/demo.cpp)
  target_link_libraries(feedarch_demo PRIVATE feedarch::core)
  add_executable(feedarch_evolve tools/evolve.cpp)
  target_link_libraries(feedarch_evolve PRIVATE feedarch::core)
  add_executable(feedarch_infinite tools/infinite.cpp)
  target_link_libraries(feedarch_infinite PRIVATE feedarch::core)
  add_executable(feedarch_random tools/random.cpp)
  target_link_libraries(feedarch_random PRIVATE feedarch::core)
  add_executable(feedarch_scenes tools/scenes.cpp)
  target_link_libraries(feedarch_scenes PRIVATE feedarch::core)
endif()

if(FEEDARCH_BUILD_TESTS)
  enable_testing()
  add_executable(feedarch_tests tests/tests.cpp)
  target_link_libraries(feedarch_tests PRIVATE feedarch::core)
  if(MSVC)
    target_link_options(feedarch_tests PRIVATE /STACK:8388608) # tests keep whole engines on the stack; Windows gives 1 MB
  endif()
  add_test(NAME dsp COMMAND feedarch_tests)
  add_test(NAME soak_30min COMMAND feedarch_tests --soak 30)
  add_test(NAME soak_60min COMMAND feedarch_tests --soak 60)
  set_tests_properties(soak_30min soak_60min PROPERTIES LABELS soak TIMEOUT 1800)
endif()

if(FEEDARCH_BUILD_PLUGIN)
  add_subdirectory(plugin)
endif()

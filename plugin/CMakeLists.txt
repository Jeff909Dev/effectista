cmake_minimum_required(VERSION 3.22)
project(DiceFx VERSION 1.3.0 LANGUAGES C CXX OBJC OBJCXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The product's visible name lives in shared/product.json (docs/architecture.md § Names): the
# bundles, the tests and the host check take it from there, and a change there reconfigures.
set(DICEFX_PRODUCT_JSON "${CMAKE_CURRENT_SOURCE_DIR}/../shared/product.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DICEFX_PRODUCT_JSON}")
file(READ "${DICEFX_PRODUCT_JSON}" DICEFX_PRODUCT)
string(JSON DICEFX_NAME GET "${DICEFX_PRODUCT}" name)
if(NOT DICEFX_NAME MATCHES "^[A-Za-z0-9][A-Za-z0-9 .-]*$")
    message(FATAL_ERROR "shared/product.json: \"${DICEFX_NAME}\" may only use letters, digits, spaces, dots and hyphens")
endif()

if(APPLE)
    # Native arch by default (fast local builds); DICEFX_UNIVERSAL=ON for arm64 + x86_64.
    option(DICEFX_UNIVERSAL "Build a universal binary" OFF)
    if(DICEFX_UNIVERSAL)
        set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "" FORCE)
    endif()
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "" FORCE)
endif()

if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/JUCE/CMakeLists.txt")
    message(FATAL_ERROR "plugin/JUCE is missing. Run 'npm run plugin:setup' first.")
endif()
add_subdirectory(JUCE)

# shared/presets.json is the only copy of the factory presets; the engine reads it at runtime.
juce_add_binary_data(DiceFxData SOURCES ../shared/presets.json)
set_target_properties(DiceFxData PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Signalsmith Stretch + Linear (header-only, MIT), see third_party/README.md. PITCH uses them.
add_library(dicefx_signalsmith INTERFACE)
target_include_directories(dicefx_signalsmith SYSTEM INTERFACE
    third_party/signalsmith-stretch/include
    third_party/signalsmith-linear/include)
if(APPLE)
    target_compile_definitions(dicefx_signalsmith INTERFACE SIGNALSMITH_USE_ACCELERATE ACCELERATE_NEW_LAPACK)
    target_link_libraries(dicefx_signalsmith INTERFACE "-framework Accelerate")
endif()

# Domain, bridge and audio engine: shared by the plugin and the test binary, compiled into each.
set(DICEFX_CORE_SOURCES
    src/domain/StepFx.cpp
    src/domain/Params.cpp
    src/domain/Presets.cpp
    src/domain/PluginState.cpp
    src/bridge/Contract.cpp
    src/audio/Analyser.cpp
    src/audio/SingleChain.cpp
    src/audio/StepEngine.cpp
    src/audio/Banks.cpp
    src/audio/Sampler.cpp
    src/audio/BuildChain.cpp
    src/audio/Engine.cpp
    src/audio/Demo.cpp
)

set(DICEFX_JUCE_DEFINES
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
)

# Listed after JUCE's warning flags so it wins: the defaulted operator== on the parameter
# structs compares doubles on purpose.
add_library(dicefx_warnings INTERFACE)
target_compile_options(dicefx_warnings INTERFACE -Wno-float-equal)

# ==============================================================================
# The build id (docs/architecture.md, "Which build"): scripts/build-plugin.mjs passes, on every
# build, the number of commits up to the one it builds and that commit's short hash (with -dirty
# when the checkout has changes). The number is each bundle's CFBundleVersion, so a later build is a
# newer one for macOS. VERSION stays the marketing version and the AU version code, whose three
# parts must each stay under 256.
set(DICEFX_BUILD_NUMBER "0" CACHE STRING "Commits up to the commit built")
set(DICEFX_COMMIT "unknown" CACHE STRING "Short hash of the commit built")

# ==============================================================================
# The plugin. The webapp is copied into each bundle by scripts/build-plugin.mjs (ui/dist or the
# placeholder), never compiled in: BinaryData would flatten its folders.
juce_add_plugin(DiceFx
    BUILD_VERSION "${DICEFX_BUILD_NUMBER}"
    PLIST_TO_MERGE "<plist><dict><key>DiceFxCommit</key><string>${DICEFX_COMMIT}</string></dict></plist>"
    COMPANY_NAME "Stepista"
    PRODUCT_NAME "${DICEFX_NAME}"
    DESCRIPTION "Tempo-synchronized multi-effect for any track"
    BUNDLE_ID "com.stepista.dicefx"
    # Standalone app icon; npm run icon regenerates it from resources/icon/icon.svg.
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon/icon-1024.png"
    PLUGIN_MANUFACTURER_CODE Stpa
    PLUGIN_CODE Dcfx
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    AU_MAIN_TYPE kAudioUnitType_Effect
    VST3_CATEGORIES Fx
    FORMATS VST3 AU Standalone
)

target_sources(DiceFx PRIVATE
    ${DICEFX_CORE_SOURCES}
    src/plugin/PluginProcessor.cpp
    src/plugin/PluginEditor.cpp
    src/plugin/PluginEntry.cpp
    src/plugin/DevicelessPlayer.cpp
    src/plugin/StepsHook.cpp
    src/plugin/MacSupport.mm
)

# Only these two files see the build id, so a new commit recompiles them and nothing else.
set_source_files_properties(src/plugin/PluginEditor.cpp src/plugin/PluginProcessor.cpp PROPERTIES COMPILE_DEFINITIONS
    "DICEFX_BUILD_NUMBER=${DICEFX_BUILD_NUMBER};DICEFX_COMMIT=\"${DICEFX_COMMIT}\"")

target_compile_definitions(DiceFx PUBLIC
    ${DICEFX_JUCE_DEFINES}
    JUCE_WEB_BROWSER=1
)

target_link_libraries(DiceFx
    PRIVATE
        DiceFxData
        dicefx_signalsmith
        juce::juce_audio_utils
        juce::juce_dsp
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
        dicefx_warnings
)

# ==============================================================================
# Tests. Built by plugin:test. They run the real DiceFxProcessor (without its editor, whose factory
# lives in PluginEntry.cpp), and `DiceFxTests --process` prints a file through it.
juce_add_console_app(DiceFxTests PRODUCT_NAME "DiceFxTests")
set_target_properties(DiceFxTests PROPERTIES EXCLUDE_FROM_ALL TRUE)

target_sources(DiceFxTests PRIVATE
    ${DICEFX_CORE_SOURCES}
    src/plugin/PluginProcessor.cpp
    src/plugin/DevicelessPlayer.cpp
    tests/TestMain.cpp
    tests/GoldenTests.cpp
    tests/ParamsTests.cpp
    tests/StateTests.cpp
    tests/StepFxTests.cpp
    tests/AnalyserTests.cpp
    tests/HoverRelayTests.cpp
    tests/Audio.cpp
    tests/SingleTests.cpp
    tests/BuildTests.cpp
    tests/BankTests.cpp
    tests/StepEngineTests.cpp
    tests/Allocations.cpp
    tests/RealtimeTests.cpp
    tests/CliTests.cpp
    tests/Cli.cpp
    tests/DemoTests.cpp
    tests/DevicelessTests.cpp
    tests/TransportTests.cpp
    tests/StereoTests.cpp
)

target_compile_definitions(DiceFxTests PRIVATE
    ${DICEFX_JUCE_DEFINES}
    JUCE_WEB_BROWSER=0
    DICEFX_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    JucePlugin_Name="${DICEFX_NAME}"
    JucePlugin_VersionString="${PROJECT_VERSION}"
)

target_link_libraries(DiceFxTests PRIVATE
    DiceFxData
    dicefx_signalsmith
    juce::juce_core
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_dsp
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
    dicefx_warnings
)

set_target_properties(DiceFxTests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

# ==============================================================================
# The host check (npm run host:check). It loads the built VST3 as a DAW does, through
# JUCE's headless VST3 host, so the instance has no editor and no window can exist. Not in
# DiceFx_All.
juce_add_console_app(DiceFxHostCheck PRODUCT_NAME "DiceFxHostCheck")
set_target_properties(DiceFxHostCheck PROPERTIES EXCLUDE_FROM_ALL TRUE RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/host-check")
target_sources(DiceFxHostCheck PRIVATE tools/host-check/HostCheck.cpp)
target_compile_definitions(DiceFxHostCheck PRIVATE ${DICEFX_JUCE_DEFINES} JUCE_PLUGINHOST_VST3=1 DICEFX_NAME="${DICEFX_NAME}")
target_link_libraries(DiceFxHostCheck PRIVATE
    juce::juce_audio_processors_headless
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
    dicefx_warnings
    "-framework CoreGraphics"
)

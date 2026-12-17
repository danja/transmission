# native/CMakeLists.txt
cmake_minimum_required(VERSION 3.20)
project(transmission_native LANGUAGES CXX)
if(APPLE)
  enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TRANSMISSION_BUILD_TESTS "Build native unit tests" ON)
option(TRANSMISSION_WITH_VST3 "Build Steinberg SDK-backed VST3 hosting tools" OFF)
option(TRANSMISSION_WITH_JACK "Build the JACK audio-device backend" OFF)
option(TRANSMISSION_WITH_NAPI "Build the Node N-API control addon" OFF)
option(TRANSMISSION_WITH_GTK_UI "Build the native GTK graph editor" OFF)
option(TRANSMISSION_WITH_JIGDAW "Build JigDAW (WebAssembly plugin-by-IRI) hosting" OFF)
set(VST3_SDK_ROOT "$ENV{HOME}/VST_SDK/vst3sdk" CACHE PATH "Path to the Steinberg VST3 SDK")
# A path rather than a fetch, for the same reason jigdaw itself takes DPF as a
# path: this is the checkout whose specification the host implements, and two
# copies would be two answers about what jig:Abi2 says.
set(JIGDAW_ROOT "$ENV{HOME}/github/jigdaw" CACHE PATH "Path to the JigDAW checkout")

add_library(transmission_engine STATIC
  src/AudioClipProcessor.cpp
  src/AudioEngine.cpp
  src/AudioGraph.cpp
  src/AudioProcessor.cpp
  src/FakeAudioDevice.cpp
  src/GraphRuntimeCompiler.cpp
  src/GraphRuntimeController.cpp
  src/JackPortIdentity.cpp
  src/MidiClipProcessor.cpp
  src/OfflineAudioRenderer.cpp
  src/PluginScanner.cpp
  src/RoutedAudioGraph.cpp
  src/SmfWriter.cpp
  src/TransportClock.cpp
  src/UiProjectCodec.cpp
)
target_include_directories(transmission_engine
  PUBLIC include
)
if(MSVC)
  target_compile_options(transmission_engine PRIVATE /W4)
else()
  target_compile_options(transmission_engine PRIVATE -Wall -Wextra -Wpedantic)
endif()
set_target_properties(transmission_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(NOT TRANSMISSION_WITH_VST3)
  # The editor references Vst3Inspector unconditionally; without VST3 hosting
  # the stub reports every inspection as unavailable instead of failing to link.
  target_sources(transmission_engine PRIVATE src/Vst3InspectorStub.cpp)
endif()

if(TRANSMISSION_WITH_JACK)
  find_path(JACK_INCLUDE_DIR jack/jack.h REQUIRED)
  find_library(JACK_LIBRARY jack REQUIRED)
  target_sources(transmission_engine PRIVATE src/JackAudioDevice.cpp)
  target_include_directories(transmission_engine PRIVATE "${JACK_INCLUDE_DIR}")
  target_link_libraries(transmission_engine PUBLIC "${JACK_LIBRARY}")
  add_executable(transmission_jack_engine_probe src/jack_engine_probe_main.cpp)
  target_link_libraries(transmission_jack_engine_probe PRIVATE transmission_engine)
  add_executable(transmission_jack_midi_source src/jack_midi_source_main.cpp)
  target_link_libraries(transmission_jack_midi_source PRIVATE "${JACK_LIBRARY}")
endif()

if(TRANSMISSION_WITH_NAPI)
  find_program(_transmission_node_exe node REQUIRED)
  # Auto-detect node_api.h from the node executable if not already provided.
  # Windows layout: node.exe and include/ are siblings in the install root.
  # Unix layout:    node is in bin/; include/ is one level above bin/.
  if(NOT NODE_API_INCLUDE_DIR)
    # Ask node where its own headers are; fs.existsSync validates the path exists.
    execute_process(
      COMMAND "${_transmission_node_exe}" -e
        "var fs=require('fs'),p=require('path'),d=p.dirname(process.execPath);\
[p.join(d,'include','node'),p.join(d,'..','include','node'),\
'/usr/include/node','/usr/local/include/node'].some(function(c){\
if(fs.existsSync(p.join(c,'node_api.h'))){process.stdout.write(c);return true;}});"
      OUTPUT_VARIABLE NODE_API_INCLUDE_DIR
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
    )
    if(NODE_API_INCLUDE_DIR)
      set(NODE_API_INCLUDE_DIR "${NODE_API_INCLUDE_DIR}"
          CACHE PATH "Directory containing node_api.h")
    endif()
  endif()
  if(NOT NODE_API_INCLUDE_DIR)
    message(FATAL_ERROR
      "Cannot find node_api.h. On Windows, download the Node.js headers tarball "
      "from nodejs.org/dist and pass -DNODE_API_INCLUDE_DIR=<dir/include/node>. "
      "node executable: ${_transmission_node_exe}")
  endif()
  add_library(transmission_native MODULE src/napi_bridge.cpp)
  target_include_directories(transmission_native PRIVATE "${NODE_API_INCLUDE_DIR}" include)
  target_link_libraries(transmission_native PRIVATE transmission_engine)
  set_target_properties(transmission_native PROPERTIES PREFIX "" SUFFIX ".node")
  if(APPLE)
    # napi_* symbols are provided by the Node.js binary at load time; macOS ld
    # requires explicit permission to leave them unresolved at link time.
    target_link_options(transmission_native PRIVATE -undefined dynamic_lookup)
  elseif(WIN32)
    # On Windows, napi_* symbols are resolved through node.lib (the node.exe import library).
    # Pass -DNODE_API_LIB=<path/to/node.lib> or place node.lib beside node.exe.
    set(NODE_API_LIB "" CACHE FILEPATH "Path to node.lib (Windows N-API import library)")
    if(NODE_API_LIB)
      target_link_libraries(transmission_native PRIVATE "${NODE_API_LIB}")
    else()
      get_filename_component(_node_bin_dir "${_transmission_node_exe}" DIRECTORY)
      if(EXISTS "${_node_bin_dir}/node.lib")
        target_link_libraries(transmission_native PRIVATE "${_node_bin_dir}/node.lib")
      else()
        message(FATAL_ERROR
          "Cannot find node.lib. Download it from nodejs.org/dist/v<ver>/win-x64/node.lib "
          "and pass -DNODE_API_LIB=<path>.")
      endif()
    endif()
  endif()
endif()

if(TRANSMISSION_WITH_JIGDAW)
  if(NOT EXISTS "${JIGDAW_ROOT}/native/jigdaw-adapter/CMakeLists.txt")
    message(FATAL_ERROR "JIGDAW_ROOT does not contain a JigDAW checkout: ${JIGDAW_ROOT}")
  endif()
  # jigdaw_core is the portable half of jigdaw's own native adapter: profile
  # parsing, fetching, integrity and the wasm3-backed module ABI. The adapter's
  # VST3 wrapper and its tests belong to that repository and are not built here.
  # wasm3 is C, and this project is otherwise C++ only.
  enable_language(C)
  set(JIGDAW_BUILD_PLUGIN OFF CACHE BOOL "" FORCE)
  set(JIGDAW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  # Defaults jigdaw's own top-level CMakeLists supplies. The adapter directory
  # is added on its own here, so they have to be supplied with it.
  set(JIGDAW_HTTPLIB_DIR "$ENV{HOME}/github/downspout/third_party/cpp-httplib"
      CACHE PATH "cpp-httplib checkout used by jigdaw_core")
  if(NOT EXISTS "${JIGDAW_HTTPLIB_DIR}/httplib.h")
    message(FATAL_ERROR
      "jigdaw_core needs cpp-httplib. Pass -DJIGDAW_HTTPLIB_DIR=<dir containing httplib.h>. "
      "Looked in: ${JIGDAW_HTTPLIB_DIR}")
  endif()
  list(APPEND CMAKE_MODULE_PATH "${JIGDAW_ROOT}/native/cmake")
  add_subdirectory("${JIGDAW_ROOT}/native/jigdaw-adapter"
                   "${CMAKE_BINARY_DIR}/jigdaw" EXCLUDE_FROM_ALL)
  add_library(transmission_jigdaw STATIC src/JigdawProcessor.cpp)
  target_include_directories(transmission_jigdaw PUBLIC include)
  target_link_libraries(transmission_jigdaw PUBLIC transmission_engine jigdaw_core)
  set_target_properties(transmission_jigdaw PROPERTIES POSITION_INDEPENDENT_CODE ON)
  add_executable(transmission_jigdaw_inspect src/jigdaw_inspect_main.cpp)
  target_link_libraries(transmission_jigdaw_inspect PRIVATE transmission_jigdaw)
  add_executable(transmission_jigdaw_probe src/jigdaw_probe_main.cpp)
  target_link_libraries(transmission_jigdaw_probe PRIVATE transmission_jigdaw)
endif()

if(TRANSMISSION_WITH_VST3)
  if(NOT EXISTS "${VST3_SDK_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR "VST3_SDK_ROOT does not contain a VST3 SDK: ${VST3_SDK_ROOT}")
  endif()
  # Hosting tools do not need VSTGUI or plugin editor dependencies.
  set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "Disable VSTGUI for metadata-only build" FORCE)
  set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "Disable SDK hosting examples" FORCE)
  set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "Disable SDK plugin examples" FORCE)
  add_subdirectory("${VST3_SDK_ROOT}" "${CMAKE_BINARY_DIR}/vst3sdk" EXCLUDE_FROM_ALL)
  if(WIN32)
    set(TRANSMISSION_VST3_MODULE_SRC
      "${VST3_SDK_ROOT}/public.sdk/source/vst/hosting/module_win32.cpp")
  elseif(APPLE)
    set(TRANSMISSION_VST3_MODULE_SRC
      "${VST3_SDK_ROOT}/public.sdk/source/vst/hosting/module_mac.mm")
  else()
    set(TRANSMISSION_VST3_MODULE_SRC
      "${VST3_SDK_ROOT}/public.sdk/source/vst/hosting/module_linux.cpp")
  endif()
  add_library(transmission_vst3_inspector STATIC
    src/Vst3Inspector.cpp
    src/Vst3MidiEventConversion.cpp
    src/Vst3OfflineProbe.cpp
    src/Vst3Processor.cpp
    "${VST3_SDK_ROOT}/public.sdk/source/common/memorystream.cpp"
    "${VST3_SDK_ROOT}/public.sdk/source/vst/hosting/plugprovider.cpp"
    "${TRANSMISSION_VST3_MODULE_SRC}"
  )
  target_include_directories(transmission_vst3_inspector PUBLIC include "${VST3_SDK_ROOT}")
  target_link_libraries(transmission_vst3_inspector PRIVATE sdk_hosting)
  if(APPLE)
    set_source_files_properties("${VST3_SDK_ROOT}/public.sdk/source/vst/hosting/module_mac.mm"
      PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(transmission_vst3_inspector PRIVATE "-framework CoreFoundation" "-framework Foundation")
  elseif(UNIX)
    target_link_libraries(transmission_vst3_inspector PRIVATE dl)
  endif()
  target_compile_features(transmission_vst3_inspector PRIVATE cxx_std_17)
  if(MSVC)
    # module_win32.cpp uses path.u8string() expecting std::string (C++17 behaviour).
    # In C++20 MSVC, u8string() returns std::u8string (char8_t), breaking the call.
    # /Zc:char8_t- restores the C++17 semantics for this target only.
    target_compile_options(transmission_vst3_inspector PRIVATE /Zc:char8_t-)
  endif()
  set_target_properties(transmission_vst3_inspector sdk_hosting sdk_common base pluginterfaces
                        PROPERTIES POSITION_INDEPENDENT_CODE ON)
  add_executable(transmission_vst3_inspect src/vst3_inspect_main.cpp)
  target_link_libraries(transmission_vst3_inspect PRIVATE transmission_vst3_inspector)
  add_executable(transmission_vst3_offline src/vst3_offline_probe_main.cpp)
  target_link_libraries(transmission_vst3_offline PRIVATE transmission_vst3_inspector)
  add_executable(transmission_vst3_graph_probe src/vst3_graph_probe_main.cpp)
  target_link_libraries(transmission_vst3_graph_probe PRIVATE transmission_vst3_inspector transmission_engine)
  add_executable(transmission_vst3_engine_probe src/vst3_engine_probe_main.cpp)
  target_link_libraries(transmission_vst3_engine_probe PRIVATE transmission_vst3_inspector transmission_engine)
  add_executable(transmission_vst3_chain_probe src/vst3_chain_probe_main.cpp)
  target_link_libraries(transmission_vst3_chain_probe PRIVATE transmission_vst3_inspector transmission_engine)
  add_executable(transmission_vst3_project_probe src/vst3_project_probe_main.cpp)
  target_link_libraries(transmission_vst3_project_probe PRIVATE transmission_vst3_inspector transmission_engine)
  if(TRANSMISSION_WITH_JIGDAW)
    # The headless project probe is what "no audio from a project" is diagnosed
    # with, so it has to be able to run every node kind a project can contain.
    target_compile_definitions(transmission_vst3_project_probe PRIVATE TRANSMISSION_WITH_JIGDAW=1)
    target_link_libraries(transmission_vst3_project_probe PRIVATE transmission_jigdaw)
  endif()
  if(TRANSMISSION_WITH_JACK)
    add_executable(transmission_vst3_jack_chain_probe
      src/vst3_jack_chain_probe_main.cpp
      src/JackConnectionManager.cpp
    )
    target_compile_definitions(transmission_vst3_jack_chain_probe
      PRIVATE TRANSMISSION_UI_WITH_JACK=1
    )
    target_link_libraries(transmission_vst3_jack_chain_probe PRIVATE transmission_vst3_inspector transmission_engine)
  endif()
endif()

if(TRANSMISSION_WITH_NAPI AND TRANSMISSION_WITH_VST3)
  target_compile_definitions(transmission_native PRIVATE TRANSMISSION_NAPI_WITH_VST3=1)
  target_link_libraries(transmission_native PRIVATE transmission_vst3_inspector)
endif()
if(TRANSMISSION_WITH_NAPI AND TRANSMISSION_WITH_JACK)
  target_compile_definitions(transmission_native PRIVATE TRANSMISSION_NAPI_WITH_JACK=1)
endif()
if(TRANSMISSION_WITH_NAPI AND TRANSMISSION_WITH_JIGDAW)
  target_compile_definitions(transmission_native PRIVATE TRANSMISSION_NAPI_WITH_JIGDAW=1)
  target_link_libraries(transmission_native PRIVATE transmission_jigdaw)
endif()

# JACK/PipeWire and the Node bridge sit behind these stable engine interfaces.
# Keeping the default target dependency-free makes lifecycle tests fast.
if(TRANSMISSION_BUILD_TESTS)
  enable_testing()
  add_executable(transmission_engine_test tests/AudioEngineTest.cpp)
  target_link_libraries(transmission_engine_test PRIVATE transmission_engine)
  add_test(NAME transmission_engine_test COMMAND transmission_engine_test)
  add_executable(transmission_plugin_scanner_test tests/PluginScannerTest.cpp)
  target_link_libraries(transmission_plugin_scanner_test PRIVATE transmission_engine)
  add_test(NAME transmission_plugin_scanner_test COMMAND transmission_plugin_scanner_test)
  add_executable(transmission_audio_processor_test tests/AudioProcessorTest.cpp)
  target_link_libraries(transmission_audio_processor_test PRIVATE transmission_engine)
  add_test(NAME transmission_audio_processor_test COMMAND transmission_audio_processor_test)
  add_executable(transmission_audio_graph_test tests/AudioGraphTest.cpp)
  target_link_libraries(transmission_audio_graph_test PRIVATE transmission_engine)
  add_test(NAME transmission_audio_graph_test COMMAND transmission_audio_graph_test)
  add_executable(transmission_routed_audio_graph_test tests/RoutedAudioGraphTest.cpp)
  target_link_libraries(transmission_routed_audio_graph_test PRIVATE transmission_engine)
  add_test(NAME transmission_routed_audio_graph_test COMMAND transmission_routed_audio_graph_test)
  add_executable(transmission_graph_runtime_compiler_test tests/GraphRuntimeCompilerTest.cpp)
  target_link_libraries(transmission_graph_runtime_compiler_test PRIVATE transmission_engine)
  add_test(NAME transmission_graph_runtime_compiler_test COMMAND transmission_graph_runtime_compiler_test)
  add_executable(transmission_graph_runtime_controller_test tests/GraphRuntimeControllerTest.cpp)
  target_link_libraries(transmission_graph_runtime_controller_test PRIVATE transmission_engine)
  add_test(NAME transmission_graph_runtime_controller_test COMMAND transmission_graph_runtime_controller_test)
  add_executable(transmission_ui_project_codec_test tests/UiProjectCodecTest.cpp)
  target_link_libraries(transmission_ui_project_codec_test PRIVATE transmission_engine)
  add_test(NAME transmission_ui_project_codec_test COMMAND transmission_ui_project_codec_test)
  add_executable(transmission_jack_port_identity_test tests/JackPortIdentityTest.cpp)
  target_link_libraries(transmission_jack_port_identity_test PRIVATE transmission_engine)
  add_test(NAME transmission_jack_port_identity_test COMMAND transmission_jack_port_identity_test)
  add_executable(transmission_audio_device_test tests/AudioDeviceTest.cpp)
  target_link_libraries(transmission_audio_device_test PRIVATE transmission_engine)
  add_test(NAME transmission_audio_device_test COMMAND transmission_audio_device_test)
  add_executable(transmission_offline_audio_renderer_test
    tests/OfflineAudioRendererTest.cpp)
  target_link_libraries(transmission_offline_audio_renderer_test
    PRIVATE transmission_engine)
  add_test(NAME transmission_offline_audio_renderer_test
    COMMAND transmission_offline_audio_renderer_test)
  if(TRANSMISSION_WITH_JACK)
    add_executable(transmission_jack_audio_device_test tests/JackAudioDeviceTest.cpp)
    target_link_libraries(transmission_jack_audio_device_test PRIVATE transmission_engine)
    add_test(NAME transmission_jack_audio_device_test COMMAND transmission_jack_audio_device_test)
  endif()
  if(TRANSMISSION_WITH_VST3)
    add_executable(transmission_vst3_midi_event_conversion_test
      tests/Vst3MidiEventConversionTest.cpp)
    target_link_libraries(transmission_vst3_midi_event_conversion_test
      PRIVATE transmission_vst3_inspector)
    target_compile_options(transmission_vst3_midi_event_conversion_test
      PRIVATE -UNDEBUG)
    add_test(NAME transmission_vst3_midi_event_conversion_test
      COMMAND transmission_vst3_midi_event_conversion_test)
    add_executable(transmission_vst3_host_context_test
      tests/Vst3HostContextTest.cpp)
    target_link_libraries(transmission_vst3_host_context_test
      PRIVATE transmission_vst3_inspector)
    target_compile_options(transmission_vst3_host_context_test
      PRIVATE -UNDEBUG)
    add_test(NAME transmission_vst3_host_context_test
      COMMAND transmission_vst3_host_context_test)
  endif()
  if(TRANSMISSION_WITH_JIGDAW)
    add_executable(transmission_jigdaw_processor_test tests/JigdawProcessorTest.cpp)
    target_link_libraries(transmission_jigdaw_processor_test PRIVATE transmission_jigdaw)
    target_compile_definitions(transmission_jigdaw_processor_test
      PRIVATE TRANSMISSION_JIGDAW_PLUGIN_ROOT="${JIGDAW_ROOT}/plugins")
    # A Release build defines NDEBUG, and a test whose assertions are compiled
    # out passes whatever it is given.
    target_compile_options(transmission_jigdaw_processor_test PRIVATE -UNDEBUG)
    add_test(NAME transmission_jigdaw_processor_test
      COMMAND transmission_jigdaw_processor_test)
    # The worked plugins live in the jigdaw checkout. Without them there is
    # nothing to load, and a skip says so rather than reporting a pass.
    set_tests_properties(transmission_jigdaw_processor_test PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  add_executable(transmission_transport_test tests/TransportClockTest.cpp)
  target_link_libraries(transmission_transport_test PRIVATE transmission_engine)
  add_test(NAME transmission_transport_test COMMAND transmission_transport_test)
endif()

if(TRANSMISSION_WITH_GTK_UI)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
  add_executable(transmission_graph_ui
    src/native_graph_ui_main.cpp
    src/JackConnectionManager.cpp
    src/Vst3EditorHost.cpp
  )
  # Header-only. Supplies the Linux VST3 run loop that the specification says
  # a host must provide, which the engine needs as much as the UI does.
  target_sources(transmission_graph_ui PRIVATE src/Vst3HostContext.h)
  target_link_libraries(transmission_graph_ui PRIVATE PkgConfig::GTK3 transmission_engine)
  target_include_directories(transmission_graph_ui PRIVATE include)
  if(MSVC)
    target_compile_options(transmission_graph_ui PRIVATE /W4)
  else()
    target_compile_options(transmission_graph_ui PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  if(TRANSMISSION_WITH_VST3)
    target_compile_definitions(transmission_graph_ui PRIVATE TRANSMISSION_UI_WITH_VST3=1)
    target_include_directories(transmission_graph_ui PRIVATE "${VST3_SDK_ROOT}")
    target_link_libraries(transmission_graph_ui PRIVATE transmission_vst3_inspector)
    # The Add Plugin dialog runs the inspector as a child process so a broken
    # plugin cannot take the editor down; that executable must exist beside
    # the UI binary, or every scan reports zero plugins.
    add_dependencies(transmission_graph_ui transmission_vst3_inspect)
    find_package(X11 REQUIRED)
    target_link_libraries(transmission_graph_ui PRIVATE X11::X11)
  endif()
  if(TRANSMISSION_WITH_JACK)
    find_path(TRANSMISSION_UI_JACK_INCLUDE_DIR jack/jack.h REQUIRED)
    find_library(TRANSMISSION_UI_JACK_LIBRARY jack REQUIRED)
    target_compile_definitions(transmission_graph_ui PRIVATE TRANSMISSION_UI_WITH_JACK=1)
    target_include_directories(transmission_graph_ui PRIVATE "${TRANSMISSION_UI_JACK_INCLUDE_DIR}")
    target_link_libraries(transmission_graph_ui PRIVATE "${TRANSMISSION_UI_JACK_LIBRARY}")
  endif()
  if(TRANSMISSION_WITH_JIGDAW)
    target_compile_definitions(transmission_graph_ui PRIVATE TRANSMISSION_UI_WITH_JIGDAW=1)
    target_link_libraries(transmission_graph_ui PRIVATE transmission_jigdaw)
  endif()
  find_package(CURL)
  if(CURL_FOUND)
    target_compile_definitions(transmission_graph_ui PRIVATE TRANSMISSION_UI_WITH_LIVE_SERVER=1)
    target_link_libraries(transmission_graph_ui PRIVATE CURL::libcurl)
  endif()
endif()

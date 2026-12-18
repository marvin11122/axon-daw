cmake_minimum_required(VERSION 3.22)
project(AXON VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(AXON_WARNINGS -Wall -Wextra -Wno-unused-parameter)
set(AXON_RELEASE_FLAGS -O3 -fno-math-errno -ffp-contract=fast)

# ---------------------------------------------------------------- core -------
add_library(axon_core STATIC
  src/core/axon.cpp
)
target_include_directories(axon_core PUBLIC src/core)
target_compile_options(axon_core PRIVATE ${AXON_WARNINGS})
target_compile_options(axon_core PRIVATE $<$<CONFIG:Release>:${AXON_RELEASE_FLAGS}>)

# --------------------------------------------------------------- tests -------
add_executable(axon_tests tests/engine_test.cpp)
target_link_libraries(axon_tests PRIVATE axon_core)
target_compile_options(axon_tests PRIVATE ${AXON_WARNINGS})
find_package(Threads REQUIRED)
target_link_libraries(axon_tests PRIVATE Threads::Threads)

# ------------------------------------------------------------ alsa backend ----
find_package(PkgConfig REQUIRED)
pkg_check_modules(ALSA IMPORTED_TARGET alsa)
if(ALSA_FOUND)
  target_sources(axon_core PRIVATE src/core/audio_alsa.cpp)
  target_link_libraries(axon_core PUBLIC PkgConfig::ALSA)
  target_compile_definitions(axon_core PUBLIC AXON_HAVE_ALSA=1)
  message(STATUS "ALSA backend: enabled")
endif()

# ------------------------------------------------------------------- ui ------
option(AXON_BUILD_UI "Build the SDL2/OpenGL GUI" ON)
if(AXON_BUILD_UI)
  pkg_check_modules(SDL2 IMPORTED_TARGET sdl2)
  if(SDL2_FOUND)
    find_package(OpenGL REQUIRED)
    add_library(axon_imgui STATIC
      third_party/imgui/imgui.cpp
      third_party/imgui/imgui_draw.cpp
      third_party/imgui/imgui_tables.cpp
      third_party/imgui/imgui_widgets.cpp
      third_party/imgui/backends/imgui_impl_sdl2.cpp
      third_party/imgui/backends/imgui_impl_opengl2.cpp
    )
    target_include_directories(axon_imgui PUBLIC third_party/imgui third_party/imgui/backends)
    target_link_libraries(axon_imgui PUBLIC PkgConfig::SDL2 OpenGL::GL)

    # VST3 hosting: pluginterfaces (headers) + the few base sources we need
    # for iid definitions and UTF string handling. No public.sdk dependency.
    add_library(axon_vst3 STATIC
      src/core/vst3_host.cpp
      third_party/vst3sdk/base/source/baseiids.cpp
      third_party/vst3sdk/pluginterfaces/base/coreiids.cpp
      third_party/vst3sdk/base/source/fstring.cpp
      third_party/vst3sdk/base/source/fdebug.cpp
      third_party/vst3sdk/base/source/fobject.cpp
      third_party/vst3sdk/base/source/updatehandler.cpp
      third_party/vst3sdk/base/source/fbuffer.cpp
      third_party/vst3sdk/base/source/fstreamer.cpp
      third_party/vst3sdk/base/thread/source/flock.cpp
    )
    target_include_directories(axon_vst3 PUBLIC third_party/vst3sdk src/core)
    target_compile_definitions(axon_vst3 PUBLIC VST3Sdk_FOUND=1)
    # INIT_CLASS_IID makes DECLARE_CLASS_IID emit the FUID storage. Apply it
    # ONLY to our host source: SDK .cpp files already call DEF_CLASS_IID and
    # would otherwise redefine the same symbols.
    set_source_files_properties(src/core/vst3_host.cpp PROPERTIES
        COMPILE_DEFINITIONS "INIT_CLASS_IID=1")
    target_link_libraries(axon_vst3 PUBLIC ${CMAKE_DL_LIBS} Threads::Threads)
    target_compile_options(axon_vst3 PRIVATE -Wno-unused-parameter -Wno-multichar)

    # Native X11 child windows host original VST3 IPlugView editors.
    pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)

    add_executable(axon
      src/ui/main.cpp
      src/ui/vst3_window_manager.cpp
    )
    target_compile_definitions(axon PRIVATE INIT_CLASS_IID=1)
    target_link_libraries(axon PRIVATE axon_core axon_vst3 axon_imgui PkgConfig::X11 Threads::Threads ${CMAKE_DL_LIBS})
    target_compile_options(axon PRIVATE ${AXON_WARNINGS} $<$<CONFIG:Release>:${AXON_RELEASE_FLAGS}>)
    target_include_directories(axon PRIVATE src/core src/ui)
    message(STATUS "GUI: enabled (SDL2 ${SDL2_VERSION})")

    # Headless VST3 host test (no display needed)
    add_executable(axon_integration_test tests/integration_test.cpp)
    target_compile_definitions(axon_integration_test PRIVATE INIT_CLASS_IID=1)
    target_link_libraries(axon_integration_test PRIVATE axon_core axon_vst3 ${CMAKE_DL_LIBS})
    target_compile_options(axon_integration_test PRIVATE -Wno-unused-parameter)

    add_executable(axon_vst3_test tests/vst3_host_test.cpp)
    target_compile_definitions(axon_vst3_test PRIVATE INIT_CLASS_IID=1)
    target_link_libraries(axon_vst3_test PRIVATE axon_vst3)
    target_compile_options(axon_vst3_test PRIVATE -Wno-unused-parameter)
  else()
    message(STATUS "GUI: disabled (SDL2 not found)")
  endif()
endif()

if(TARGET axon)
  install(TARGETS axon RUNTIME DESTINATION bin)
endif()

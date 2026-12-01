cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" OFF)
option(ENABLE_QT "Use Qt functionality" OFF)
option(NSUITE_BUILD_TESTS "Build CPU reference tests" ON)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets Core)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
endif()

# Filters: libobs only. Must never include Qt or obs-frontend-api headers so
# they can move to a separate module later.
set(
  NSUITE_FILTER_SOURCES
  src/filters/common/buffer-share.hpp
  src/filters/common/render-util.cpp
  src/filters/common/render-util.hpp
  src/filters/blur/blur-core.cpp
  src/filters/blur/blur-core.hpp
  src/filters/blur/blur-filter.cpp
  src/filters/blur/blur-filter.hpp
)

# Input sources: libobs only, same rule as the filters.
set(
  NSUITE_INPUT_SOURCES
  src/inputs/spout/spout-capture.cpp
  src/inputs/spout/spout-capture.hpp
  src/inputs/spout/spout-retry.hpp
  src/inputs/spout/spout-sdk.cpp
  src/inputs/spout/spout-sdk.hpp
)

# UI: Qt / obs-frontend-api. Empty for now.
set(NSUITE_UI_SOURCES)

# Spout2 SDK (BSD-2-Clause), pinned by version and hash. Only its protocol
# files are built (sender registry, shared memory, access lock and frame
# count; see src/inputs/spout/spout-sdk.hpp). Its own CMakeLists is not run:
# it switches the whole build to the static CRT (/MT) and builds OpenGL code.
# SOURCE_SUBDIR points at a directory without a CMakeLists, so
# FetchContent_MakeAvailable only downloads and extracts.
include(FetchContent)
FetchContent_Declare(
  spout2
  URL https://github.com/leadedge/Spout2/archive/refs/tags/2.007.018.tar.gz
  URL_HASH SHA256=8200dd90b20cc0b2acbb3879f907b62b83f596c99a4c6ba0c61c38c94cdafcc5
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR no-cmake
)
FetchContent_MakeAvailable(spout2)
set(_spout_sdk_dir "${spout2_SOURCE_DIR}/SPOUTSDK/SpoutGL")
add_library(
  nsuite-spout-sdk
  STATIC
  "${_spout_sdk_dir}/SpoutFrameCount.cpp"
  "${_spout_sdk_dir}/SpoutSenderNames.cpp"
  "${_spout_sdk_dir}/SpoutSharedMemory.cpp"
  "${_spout_sdk_dir}/SpoutUtils.cpp"
)
target_include_directories(nsuite-spout-sdk SYSTEM PUBLIC "${_spout_sdk_dir}")
# Third-party code: no warnings.
target_compile_options(nsuite-spout-sdk PRIVATE /W0)
# SpoutUtils.cpp imports TaskDialogIndirect and LoadIconMetric, which exist
# only in comctl32 v6. A static import would make LoadLibrary of any module
# linking the SDK fail in processes without a comctl32 v6 manifest (e.g. the
# headless tests). The code we use never calls them, so load it on demand.
target_link_options(nsuite-spout-sdk INTERFACE /DELAYLOAD:COMCTL32.dll)
target_link_libraries(nsuite-spout-sdk INTERFACE delayimp)
set_target_properties(nsuite-spout-sdk PROPERTIES FOLDER deps)

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE src/plugin-main.cpp ${NSUITE_FILTER_SOURCES} ${NSUITE_INPUT_SOURCES}
)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE nsuite-spout-sdk)
if(ENABLE_QT)
  target_sources(${CMAKE_PROJECT_NAME} PRIVATE ${NSUITE_UI_SOURCES})
endif()
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE src)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

if(NSUITE_BUILD_TESTS)
  enable_testing()
  add_executable(blur-core-test tests/blur-core-test.cpp src/filters/blur/blur-core.cpp)
  target_include_directories(blur-core-test PRIVATE src)
  add_test(NAME blur-core-test COMMAND blur-core-test)
  add_executable(spout-retry-test tests/spout-retry-test.cpp)
  target_include_directories(spout-retry-test PRIVATE src)
  add_test(NAME spout-retry-test COMMAND spout-retry-test)

  # Headless libobs + D3D11 programs. Run with tests/run-gpu-test.bat and tests/run-bench.bat.
  if(WIN32)
    add_executable(
      blur-gpu-test
      tests/gpu/blur-gpu-test.cpp
      tests/gpu/obs-harness.cpp
      src/filters/blur/blur-core.cpp
    )
    target_include_directories(blur-gpu-test PRIVATE src)
    target_link_libraries(blur-gpu-test PRIVATE OBS::libobs)
    add_dependencies(blur-gpu-test ${CMAKE_PROJECT_NAME})

    # Acts as a Spout sender through the SDK and checks what the source receives.
    add_executable(spout-gpu-test tests/gpu/spout-gpu-test.cpp tests/gpu/obs-harness.cpp)
    target_link_libraries(spout-gpu-test PRIVATE OBS::libobs nsuite-spout-sdk)
    add_dependencies(spout-gpu-test ${CMAKE_PROJECT_NAME})
    add_dependencies(spout-gpu-test spout-test-sender)

    # A Spout sender in its own process: for spout-gpu-test and for checking by hand in OBS.
    add_executable(spout-test-sender tests/gpu/spout-test-sender.cpp)
    target_link_libraries(spout-test-sender PRIVATE nsuite-spout-sdk d3d11)

    add_executable(blur-bench tests/gpu/blur-bench.cpp tests/gpu/obs-harness.cpp)
    target_link_libraries(blur-bench PRIVATE OBS::libobs)
    add_dependencies(blur-bench ${CMAKE_PROJECT_NAME})
  endif()
endif()

# Developer tools. Qt is used here only; the plugin's filters stay Qt-free.
option(NSUITE_BUILD_TOOLS "Build developer tools (needs Qt from .deps)" ON)
if(NSUITE_BUILD_TOOLS)
  find_package(Qt6 COMPONENTS Core Gui REQUIRED)
  add_executable(blur-preview tools/blur-preview/blur-preview.cpp src/filters/blur/blur-core.cpp)
  target_include_directories(blur-preview PRIVATE src)
  target_link_libraries(blur-preview PRIVATE Qt6::Core Qt6::Gui)
endif()

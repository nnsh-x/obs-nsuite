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

# UI: Qt / obs-frontend-api. Empty for now.
set(NSUITE_UI_SOURCES)

target_sources(${CMAKE_PROJECT_NAME} PRIVATE src/plugin-main.cpp ${NSUITE_FILTER_SOURCES})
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

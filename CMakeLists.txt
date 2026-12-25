cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" OFF)
option(ENABLE_QT "Use Qt functionality" OFF)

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

set(OpenCV_STATIC ON)
find_package(OpenCV 4 REQUIRED COMPONENTS core imgproc dnn objdetect imgcodecs videoio
  PATHS "${CMAKE_CURRENT_SOURCE_DIR}/.deps/opencv" NO_DEFAULT_PATH)

# Everything that does not need OBS, so it can be tested alone.
add_library(blurry-core STATIC
    src/core/enrollment.cpp
    src/core/enrollment.h
    src/core/face-detector.cpp
    src/core/face-detector.h
    src/core/face-recognizer.cpp
    src/core/face-recognizer.h
    src/core/face-worker.cpp
    src/core/face-worker.h
    src/core/lock.cpp
    src/core/lock.h
    src/core/model-file.cpp
    src/core/model-file.h
    src/core/regions.cpp
    src/core/regions.h
    src/core/tracker.cpp
    src/core/tracker.h
)
target_include_directories(blurry-core PUBLIC src)
target_include_directories(blurry-core SYSTEM PUBLIC ${OpenCV_INCLUDE_DIRS})
target_compile_definitions(blurry-core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(blurry-core PUBLIC opencv_core opencv_imgproc opencv_dnn opencv_objdetect bcrypt crypt32)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE blurry-core)

target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    src/plugin-main.cpp
    src/obs/blurry-filter.cpp
    src/obs/blurry-filter.h
    src/obs/hotkeys.cpp
    src/obs/hotkeys.h
    src/obs/pixelate-renderer.cpp
    src/obs/pixelate-renderer.h
    src/ui/lock-dialog.cpp
    src/ui/lock-dialog.h
)
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE src)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

option(ENABLE_TESTS "Build the tests" ON)
if(ENABLE_TESTS)
  add_executable(obs-smoke tests/obs-smoke.cpp src/obs/pixelate-renderer.cpp)
  target_link_libraries(obs-smoke PRIVATE OBS::libobs plugin-support blurry-core opencv_imgcodecs)
  add_executable(core-test tests/core-test.cpp)
  target_link_libraries(core-test PRIVATE blurry-core opencv_imgcodecs opencv_videoio)
  add_executable(people-test tests/people-test.cpp)
  target_link_libraries(people-test PRIVATE blurry-core opencv_imgcodecs opencv_videoio)
  add_executable(ui-test tests/ui-test.cpp src/ui/lock-dialog.cpp)
  target_link_libraries(ui-test PRIVATE blurry-core opencv_imgcodecs Qt6::Core Qt6::Widgets)
  add_executable(clip-check tests/clip-check.cpp)
  target_link_libraries(clip-check PRIVATE blurry-core opencv_imgcodecs opencv_videoio)
endif()

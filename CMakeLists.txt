cmake_minimum_required(VERSION 3.16)
project(yt-storage VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release
    CACHE STRING
      "Choose the type of build (Debug or Release)" FORCE)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
option(USE_INSTALL_RESOURCE_PATH "Set resource path to install location" OFF)

set(BUILD_SHARED_LIBS OFF)

if(MSVC)
  # Sources and UI strings are UTF-8.
  add_compile_options(/utf-8 /W3)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

find_package(OpenCV REQUIRED)

set(YT_SOURCES
  src/audio.cpp
  src/crypto.cpp
  src/decrypter.cpp
  src/encrypter.cpp
  src/ffmpeg.cpp
  src/format.cpp
  src/library.cpp
  src/reed_solomon.cpp
  src/youtube.cpp
)

# Listed explicitly: the bundled libs contain nested copies of each other
# (e.g. lib/brewtils/lib/logger), which a recursive glob would compile twice.
set(YT_LIB_SOURCES
  lib/logger/src/config.cpp
  lib/logger/src/log.cpp
  lib/json/src/object.cpp
  lib/json/src/parse.cpp
  lib/brewtils/src/base64.cpp
  lib/brewtils/src/date.cpp
  lib/brewtils/src/os.cpp
  lib/brewtils/src/os/dir.cpp
  lib/brewtils/src/os/file.cpp
  lib/brewtils/src/string.cpp
  lib/brewtils/src/url.cpp
  lib/brewtils/src/uuid.cpp
)

# These depend on POSIX APIs (setenv, sys/socket.h).
if(NOT WIN32)
  list(APPEND YT_LIB_SOURCES
    lib/brewtils/src/env.cpp
    lib/brewtils/src/sys.cpp
  )
endif()

set(YT_INCLUDE_DIRS
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/lib/logger/include
  ${CMAKE_CURRENT_SOURCE_DIR}/lib/brewtils/include
  ${CMAKE_CURRENT_SOURCE_DIR}/lib/json/include
  ${CMAKE_CURRENT_SOURCE_DIR}/lib/zippuccino/include
)

# Command line example.
add_executable(${PROJECT_NAME}
  ./example/main.cpp

  ${YT_SOURCES}
  ${YT_LIB_SOURCES}
)
target_include_directories(${PROJECT_NAME}
  PUBLIC
    $<INSTALL_INTERFACE:include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:lib/logger/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib/logger/include>
    $<INSTALL_INTERFACE:lib/brewtils/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib/brewtils/include>
    $<INSTALL_INTERFACE:lib/json/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib/json/include>
    $<INSTALL_INTERFACE:lib/zippuccino/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/lib/zippuccino/include>
)
target_link_libraries(${PROJECT_NAME}
  PRIVATE
    ${OpenCV_LIBS}
)
if(WIN32)
  target_link_libraries(${PROJECT_NAME} PRIVATE winhttp bcrypt)
endif()

# Windows GUI application.
add_executable(${PROJECT_NAME}-gui WIN32
  gui/main.cpp

  ${YT_SOURCES}
  ${YT_LIB_SOURCES}
)
target_include_directories(${PROJECT_NAME}-gui PRIVATE ${YT_INCLUDE_DIRS})
target_link_libraries(${PROJECT_NAME}-gui
  PRIVATE
    ${OpenCV_LIBS}
    comctl32
    comdlg32
    ole32
    shell32
    winhttp bcrypt
)

if(WIN32)
  get_filename_component(OPENCV_BIN_DIR "${OpenCV_DIR}/../bin" ABSOLUTE)
  file(GLOB OPENCV_DLLS "${OPENCV_BIN_DIR}/*.dll")
  list(FILTER OPENCV_DLLS EXCLUDE REGEX "d[.]dll$")
  foreach(OPENCV_DLL ${OPENCV_DLLS})
    add_custom_command(TARGET ${PROJECT_NAME}-gui POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "${OPENCV_DLL}" "$<TARGET_FILE_DIR:${PROJECT_NAME}-gui>")
  endforeach()
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(recovery-test tests/recovery.cpp src/reed_solomon.cpp)
  target_include_directories(recovery-test PRIVATE include)
  add_test(NAME pixel-recovery COMMAND recovery-test)
endif()

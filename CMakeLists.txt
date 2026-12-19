cmake_minimum_required(VERSION 3.20)

# Defaults keep the meaning of the old build.sh: RelWithDebInfo is the
# optimized build with asserts. Release adds NDEBUG and drops debug info.
set(CMAKE_C_FLAGS_DEBUG "-O0 -g" CACHE STRING "")
set(CMAKE_C_FLAGS_RELWITHDEBINFO "-O3 -g" CACHE STRING "")
set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG" CACHE STRING "")

project(lite VERSION 1.11 LANGUAGES C)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(LITE_DEV "Developer tooling, e.g. core:dump-glyph-cache" OFF)
option(LITE_NATIVE "Tune for the build machine (-march=native)" ON)
if(CMAKE_CROSSCOMPILING)
  set(LITE_NATIVE OFF CACHE BOOL "" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_program(CCACHE ccache)
if(CCACHE)
  set(CMAKE_C_COMPILER_LAUNCHER ${CCACHE})
endif()

include(GNUInstallDirs)
include(ExternalProject)
include(CheckIPOSupported)
include(ProcessorCount)

set(MARCH_FLAGS "")
if(LITE_NATIVE)
  set(MARCH_FLAGS -march=native)
endif()

# LuaJIT

find_program(MAKE_EXECUTABLE NAMES gmake make REQUIRED)
ProcessorCount(JOBS)
if(JOBS EQUAL 0)
  set(JOBS 4)
endif()

set(LUAJIT_DIR ${CMAKE_BINARY_DIR}/luajit)
set(LUAJIT_LIB ${LUAJIT_DIR}/src/libluajit.a)
list(JOIN MARCH_FLAGS " " LUAJIT_MARCH)
set(LUAJIT_ARGS
  "CCOPT=-O3 -fomit-frame-pointer ${LUAJIT_MARCH}"
  XCFLAGS=-DLUAJIT_ENABLE_LUA52COMPAT
  BUILDMODE=static
  LJCORE_O=ljamalg.o)
if(CMAKE_CROSSCOMPILING)
  string(REGEX REPLACE "gcc$" "" LUAJIT_CROSS ${CMAKE_C_COMPILER})
  list(APPEND LUAJIT_ARGS CROSS=${LUAJIT_CROSS} TARGET_SYS=${CMAKE_SYSTEM_NAME})
endif()

# Built from a copy so each build dir has its own objects. The args are
# repeated in the clean step so that changing them triggers a rebuild.
ExternalProject_Add(luajit_build
  DOWNLOAD_COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_SOURCE_DIR}/lib/LuaJIT ${LUAJIT_DIR}
  SOURCE_DIR ${LUAJIT_DIR}
  BUILD_IN_SOURCE ON
  CONFIGURE_COMMAND ${MAKE_EXECUTABLE} -C src clean ${LUAJIT_ARGS}
  BUILD_COMMAND ${MAKE_EXECUTABLE} -C src -j${JOBS} ${LUAJIT_ARGS} libluajit.a
  INSTALL_COMMAND ""
  BUILD_BYPRODUCTS ${LUAJIT_LIB})

add_library(luajit STATIC IMPORTED)
set_target_properties(luajit PROPERTIES IMPORTED_LOCATION ${LUAJIT_LIB})
target_include_directories(luajit INTERFACE ${CMAKE_SOURCE_DIR}/lib/LuaJIT/src)
add_dependencies(luajit luajit_build)

# SDL2 and libcurl

if(WIN32)
  # The bundled sdl2-config.cmake hardcodes its build machine's prefix.
  set(SDL2_ROOT ${CMAKE_SOURCE_DIR}/lib/win32/SDL2-2.0.10/x86_64-w64-mingw32
    CACHE PATH "MinGW SDL2 distribution")
  add_library(SDL2::SDL2 SHARED IMPORTED)
  set_target_properties(SDL2::SDL2 PROPERTIES
    IMPORTED_IMPLIB ${SDL2_ROOT}/lib/libSDL2.dll.a
    IMPORTED_LOCATION ${SDL2_ROOT}/bin/SDL2.dll)
  target_include_directories(SDL2::SDL2 INTERFACE ${SDL2_ROOT}/include)
  add_library(SDL2::SDL2main STATIC IMPORTED)
  set_target_properties(SDL2::SDL2main PROPERTIES
    IMPORTED_LOCATION ${SDL2_ROOT}/lib/libSDL2main.a)
else()
  find_package(SDL2 REQUIRED)
endif()
find_package(CURL REQUIRED)

# lite

add_executable(lite
  src/main.c
  src/net.c
  src/rencache.c
  src/renderer.c
  src/api/api.c
  src/api/markdown.c
  src/api/net.c
  src/api/renderer.c
  src/api/renderer_font.c
  src/api/renderer_image.c
  src/api/system.c
  src/lib/md4c/md4c.c
  src/lib/stb/stb_image.c
  src/lib/stb/stb_truetype.c)

target_include_directories(lite PRIVATE src)
target_compile_options(lite PRIVATE -Wall -fno-strict-aliasing ${MARCH_FLAGS})
target_link_options(lite PRIVATE ${MARCH_FLAGS})
if(LITE_DEV)
  target_compile_definitions(lite PRIVATE LITE_DEV)
endif()

file(RELATIVE_PATH LITE_DATADIR
  ${CMAKE_INSTALL_FULL_BINDIR} ${CMAKE_INSTALL_FULL_DATADIR}/lite)
target_compile_definitions(lite PRIVATE LITE_DATADIR="${LITE_DATADIR}")

check_ipo_supported(RESULT IPO_SUPPORTED)
if(IPO_SUPPORTED)
  set_target_properties(lite PROPERTIES
    INTERPROCEDURAL_OPTIMIZATION ON
    INTERPROCEDURAL_OPTIMIZATION_DEBUG OFF)
endif()

if(WIN32)
  enable_language(RC)
  target_sources(lite PRIVATE res/lite.rc)
  set_target_properties(lite PROPERTIES WIN32_EXECUTABLE ON)
  target_link_libraries(lite PRIVATE mingw32 SDL2::SDL2main)
endif()
target_link_libraries(lite PRIVATE luajit SDL2::SDL2 CURL::libcurl m ${CMAKE_DL_LIBS})

# Running from the build dir uses the portable layout, with live Lua sources.
file(CREATE_LINK ${CMAKE_SOURCE_DIR}/data ${CMAKE_BINARY_DIR}/data SYMBOLIC)
file(CREATE_LINK ${CMAKE_BINARY_DIR}/compile_commands.json
  ${CMAKE_SOURCE_DIR}/compile_commands.json SYMBOLIC)

# Install

if(WIN32)
  install(TARGETS lite RUNTIME DESTINATION .)
  install(DIRECTORY data DESTINATION .)
else()
  install(TARGETS lite RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(DIRECTORY data/ DESTINATION ${CMAKE_INSTALL_DATADIR}/lite)
  install(FILES res/io.github.bamless.lite.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES res/lite.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/64x64/apps)
  install(FILES res/io.github.bamless.lite.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
  install(FILES README.md LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
endif()

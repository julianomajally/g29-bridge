cmake_minimum_required(VERSION 3.16)
project(g29bridge C CXX)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()

# Homebrew's default openssl headers are OpenSSL 4; chiaki and its curl are built for OpenSSL 3.
# Keep headers and library on OpenSSL 3.
set(OPENSSL_ROOT_DIR /opt/homebrew/opt/openssl@3 CACHE PATH "" FORCE)
# chiaki finds Opus through /opt/homebrew/include, which would drag the OpenSSL 4 headers in front:
# point it at the Opus keg instead.
set(Opus_INCLUDE_DIRS /opt/homebrew/opt/opus/include CACHE PATH "" FORCE)

# chiaki-ng: library only (no GUI, no video decoder, no tests)
set(CHIAKI_ENABLE_GUI OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_CLI OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_FFMPEG_DECODER OFF CACHE STRING "" FORCE)
set(CHIAKI_ENABLE_SETSU OFF CACHE STRING "" FORCE)
set(CHIAKI_ENABLE_STEAMDECK_NATIVE OFF CACHE STRING "" FORCE)
set(CHIAKI_ENABLE_STEAM_SHORTCUT OFF CACHE BOOL "" FORCE)
set(CHIAKI_ENABLE_SPEEX OFF CACHE STRING "" FORCE)
set(CHIAKI_USE_SYSTEM_NANOPB OFF CACHE STRING "" FORCE)
set(CHIAKI_USE_SYSTEM_JERASURE OFF CACHE STRING "" FORCE)
add_subdirectory(vendor/chiaki-ng EXCLUDE_FROM_ALL)

find_package(PkgConfig REQUIRED)
pkg_check_modules(JSONC REQUIRED IMPORTED_TARGET json-c)

add_executable(g29bridge src/main.c src/g29core.c)
target_compile_options(g29bridge PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(g29bridge chiaki-lib PkgConfig::JSONC "-framework IOKit" "-framework CoreFoundation" m)
set_target_properties(g29bridge PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/bin)

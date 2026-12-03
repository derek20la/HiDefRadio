# macos/CMakeLists.txt - the Mac app's build (macOS port, step 1).
#
#   cmake -S macos -B macos/build -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build macos/build
#
# Apple Silicon first. Needs Apple clang (Xcode's command-line tools) and Homebrew's cmake and
# ninja to build (step 2b-0: CMake builds Swift - the SwiftUI app - only with Ninja or Xcode as the
# generator; an old Makefiles build folder must be deleted first); everything is linked statically
# from core/, so nothing from Homebrew is needed to run.
# The build goes into macos/build/ (ignored by git).

cmake_minimum_required(VERSION 3.22.1)

# Apple Silicon (arm64) first: the NEON paths in core/ switch on by themselves for arm64. Must be
# set before project(). (-DCMAKE_OSX_ARCHITECTURES=x86_64 on the command line would override it -
# not tried yet.)
set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "The Mac's processor type to build for")

project(hidefradio_mac C CXX)

# As Android's top level: always optimize, even in Debug builds - real-time decoding is too slow
# without it. (core/CMakeLists.txt leaves this to the project that includes it.)
set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -O2")
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -O2")

# The engine and its five libraries (libusb with its macOS backend, librtlsdr, FFTW + its NEON
# codelets, FAAD2, nrsc5): the same core/CMakeLists.txt the Android app builds from. It gives
# "hidefcore": the engine, with its plain-C API (hidef/engine.h).
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../core ${CMAKE_CURRENT_BINARY_DIR}/core)

# Step 2b-1: the audio output (audio/macaudio.cpp): the pull thread, the ring and Core Audio's
# AudioQueue - written for hidefradio in step 1b, moved out so the SwiftUI app plays through the
# same code. Plain-C API (audio/macaudio.h). Our own code: -Wall -Wextra, no warnings.
add_library(macaudio STATIC audio/macaudio.cpp)
target_compile_features(macaudio PRIVATE cxx_std_17)
target_compile_options(macaudio PRIVATE -Wall -Wextra)
target_include_directories(macaudio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/audio)
target_link_libraries(macaudio PUBLIC
        hidefcore
        "-framework AudioToolbox"
        "-framework CoreFoundation")

# Step 1b: the command-line radio (cli/hidefradio.cpp). Our own code, so the compiler is strict
# with it (-Wall -Wextra: step 1 asks for no warnings from our code). It plays through macaudio.
add_executable(hidefradio cli/hidefradio.cpp)
target_compile_features(hidefradio PRIVATE cxx_std_17)
target_compile_options(hidefradio PRIVATE -Wall -Wextra)
# (Only macaudio: the engine, hidefcore, comes with it - naming both makes the linker warn about a
# duplicate library.)
target_link_libraries(hidefradio PRIVATE macaudio)

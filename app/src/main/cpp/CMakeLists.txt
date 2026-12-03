# For more information about using CMake with Android Studio, read the
# documentation: https://d.android.com/studio/projects/add-native-code.html.
# For more examples on how to use CMake, see https://github.com/android/ndk-samples.

# Sets the minimum CMake version required for this project.
cmake_minimum_required(VERSION 3.22.1)

# Declares the project name. The project name can be accessed via ${ PROJECT_NAME},
# Since this is the top level CMakeLists.txt, the project name is also accessible
# with ${CMAKE_PROJECT_NAME} (both CMake variables are in-sync within the top level
# build script scope).
project("hidefradio")

# Always optimize native code, even in Debug builds.
# Real-time radio decoding is too slow without optimization.
# (The later -O2 overrides the Debug default of -O0.)
# (macOS port 0b-4: set here, at the top, so it covers core/ and jni.cpp alike.)
set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -O2")
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -O2")

# ---------------------------------------------------------------------------
# The engine and every library it needs (libusb, librtlsdr, FFTW + its NEON codelets, FAAD2,
# nrsc5) are built by core/CMakeLists.txt - the one copy every app builds from (macOS port:
# step 0 moved the files to core/, step 0b-4 moved their build there, unchanged). It gives us
# "hidefcore": the engine, with its plain-C API (hidef/engine.h) and all five libraries.
# ---------------------------------------------------------------------------
get_filename_component(HIDEF_CORE "${CMAKE_CURRENT_SOURCE_DIR}/../../../../core" ABSOLUTE)
add_subdirectory(${HIDEF_CORE} ${CMAKE_CURRENT_BINARY_DIR}/core)

# Creates and names a library, sets it as either STATIC
# or SHARED, and provides the relative paths to its source code.
# You can define multiple libraries, and CMake builds them for you.
# Gradle automatically packages shared libraries with your APK.
#
# In this top level CMakeLists.txt, ${CMAKE_PROJECT_NAME} is used to define
# the target library name; in the sub-module's CMakeLists.txt, ${PROJECT_NAME}
# is preferred for the same purpose.
#
# In order to load a library into your app from Java/Kotlin, you must call
# System.loadLibrary() and pass the name of the library defined here;
# for GameActivity/NativeActivity derived applications, the same library name must be
# used in the AndroidManifest.xml file.
add_library(${CMAKE_PROJECT_NAME} SHARED
        jni.cpp)                          # 0b: Kotlin's JNI functions, wrapping the engine's C API

# Specifies libraries CMake should link to your target library. You
# can link libraries from various origins, such as libraries defined in this
# build script, prebuilt third-party libraries, or Android system libraries.
target_link_libraries(${CMAKE_PROJECT_NAME}
        hidefcore   # the engine and its five libraries (core/CMakeLists.txt) - 0b-4
        android
        log)

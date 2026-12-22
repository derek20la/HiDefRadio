# core/CMakeLists.txt - the HiDef Radio engine and every library it needs, built from this one
# copy by every app (macOS port, step 0b-4).
#
# How an app uses it:
#   add_subdirectory(<repo>/core ${CMAKE_CURRENT_BINARY_DIR}/core)
#   target_link_libraries(<the app> hidefcore)
#
# hidefcore = the engine (core/src/engine.cpp), as a static library. Whatever links it gets its
# plain-C API on the include path (#include "hidef/engine.h") and nrsc5, librtlsdr, libusb, FFTW
# and FAAD2 linked in. The apps:
#   - Android: app/src/main/cpp/CMakeLists.txt, which adds jni.cpp (Kotlin's JNI functions).
#   - macOS: macos/CMakeLists.txt (the command-line radio, step 1); the macOS libusb backend
#     is below (step 1a). Anything that is neither stops with a message.
#   - (The desktop harness, tools/harness, compiles the same files with its own build.sh.)
#
# The including project sets what applies to every file, its own included: Android's top level
# keeps -O2 in Debug builds (real-time decoding is too slow without it). A new app's top level
# must do the same.
#
# Until 0b-4 all of this was in the Android CMakeLists. It moved here unchanged: the same files
# with the same flags (checked with Gradle's compile_commands.json before and after).

# ---------------------------------------------------------------------------
# NEON (build 14, the optimisation step)
# Every arm64 Android phone has NEON - 128-bit registers that do four float
# operations (or eight 16-bit ones) in one instruction; the arm64 ABI requires
# it, so no phone is left out. Three things use it when the build is arm64:
#   - the app's own FM demodulator (fmdemod.hpp via vec4.hpp - switched by the
#     compiler's own __ARM_NEON, no flag needed);
#   - nrsc5's hand-written NEON paths (HAVE_NEON: the 32-tap search filter and
#     the half-band decimators in firdecim_q15.c, the Viterbi decoder in
#     conv_neon.h) - the same code Raspberry Pi builds of nrsc5 use;
#   - FFTW's NEON codelets (the FFTs behind nrsc5), below.
# The build stays plain arm64-v8a baseline: no -march, no -mcpu, nothing beyond
# what every arm64 phone has (decision of 2026-10-07: never exclude an old phone
# over one missing instruction). No -ffast-math anywhere - results must stay
# reproducible against the survey recordings.
# (Apple Silicon is arm64 too: CMAKE_SYSTEM_PROCESSOR "arm64" switches it on there.)
#
# macOS port, build 79 (Intel Macs, for the first Mac beta): on the Mac, the processor being
# built FOR decides - the Mac build's CMAKE_OSX_ARCHITECTURES (macos/CMakeLists.txt: arm64, or
# x86_64 for the Intel half of the universal app). CMAKE_SYSTEM_PROCESSOR is the BUILDING Mac's:
# "arm64" on Apple silicon even while it builds for Intel - and then FFTW's and nrsc5's NEON code
# went to the Intel compiler and the build failed (the only thing that failed: every other part
# compiled for x86_64 as it is). A build that names no architecture (a native one) goes by the
# processor, as before; Android takes the same branches as before (its ABI, or its processor).
# ---------------------------------------------------------------------------
if (ANDROID_ABI STREQUAL "arm64-v8a")
    set(HIDEF_NEON ON)
elseif (APPLE AND CMAKE_OSX_ARCHITECTURES)
    if (CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        set(HIDEF_NEON ON)
    else ()
        set(HIDEF_NEON OFF)     # x86_64 (both at once isn't used: the universal app is two builds)
    endif ()
elseif (CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(HIDEF_NEON ON)
else ()
    set(HIDEF_NEON OFF)
endif ()
message(STATUS "HiDef Radio: NEON ${HIDEF_NEON} (ABI ${ANDROID_ABI}, processor ${CMAKE_SYSTEM_PROCESSOR}, Mac architectures ${CMAKE_OSX_ARCHITECTURES})")

# This folder (core/): the engine, nrsc5-config/ and every library under external/.
set(HIDEF_CORE ${CMAKE_CURRENT_SOURCE_DIR})

# ---------------------------------------------------------------------------
# libusb (static library)
# Talks to USB devices. We compile its C files ourselves instead of running
# its Unix ./configure script; android/config.h replaces what configure makes.
# ---------------------------------------------------------------------------
set(LIBUSB_DIR ${HIDEF_CORE}/external/libusb)

if (ANDROID)
    add_library(usb-1.0 STATIC
            # Core (works on every operating system)
            ${LIBUSB_DIR}/libusb/core.c
            ${LIBUSB_DIR}/libusb/descriptor.c
            ${LIBUSB_DIR}/libusb/hotplug.c
            ${LIBUSB_DIR}/libusb/io.c
            ${LIBUSB_DIR}/libusb/strerror.c
            ${LIBUSB_DIR}/libusb/sync.c
            # Linux/Android backend
            ${LIBUSB_DIR}/libusb/os/linux_usbfs.c
            ${LIBUSB_DIR}/libusb/os/events_posix.c
            ${LIBUSB_DIR}/libusb/os/threads_posix.c
            ${LIBUSB_DIR}/libusb/os/linux_netlink.c)

    # PRIVATE = only needed while compiling libusb itself.
    #   android/  -> where config.h lives
    #   libusb/os -> backend headers (same as libusb's own Android build)
    target_include_directories(usb-1.0 PRIVATE
            ${LIBUSB_DIR}/android
            ${LIBUSB_DIR}/libusb/os)

    # libusb writes its log messages to Logcat, which needs Android's log library.
    target_link_libraries(usb-1.0 PUBLIC log)
elseif (APPLE)
    # macOS port, step 1a: the same core files with libusb's macOS backend (darwin_usb.c, on
    # IOKit) and the same POSIX events / threads files Android uses.
    add_library(usb-1.0 STATIC
            # Core (works on every operating system)
            ${LIBUSB_DIR}/libusb/core.c
            ${LIBUSB_DIR}/libusb/descriptor.c
            ${LIBUSB_DIR}/libusb/hotplug.c
            ${LIBUSB_DIR}/libusb/io.c
            ${LIBUSB_DIR}/libusb/strerror.c
            ${LIBUSB_DIR}/libusb/sync.c
            # macOS backend
            ${LIBUSB_DIR}/libusb/os/darwin_usb.c
            ${LIBUSB_DIR}/libusb/os/events_posix.c
            ${LIBUSB_DIR}/libusb/os/threads_posix.c)

    # PRIVATE = only needed while compiling libusb itself.
    #   Xcode/    -> libusb's own config.h for macOS (what its Xcode project uses)
    #   libusb/os -> backend headers
    target_include_directories(usb-1.0 PRIVATE
            ${LIBUSB_DIR}/Xcode
            ${LIBUSB_DIR}/libusb/os)

    # What libusb's own build links on macOS (its configure.ac): the Objective-C runtime and
    # the IOKit, CoreFoundation and Security frameworks.
    target_link_libraries(usb-1.0 PUBLIC
            objc
            "-framework IOKit"
            "-framework CoreFoundation"
            "-framework Security")
else ()
    message(FATAL_ERROR "core/CMakeLists.txt: only Android and macOS are set up (macOS port, "
                        "macos/PLAN.md) - another system needs its libusb backend added here")
endif ()

# PUBLIC = also given to anything that links libusb, so our code
# (and librtlsdr next step) can #include <libusb.h>.
target_include_directories(usb-1.0 PUBLIC
        ${LIBUSB_DIR}/libusb)

# ---------------------------------------------------------------------------
# librtlsdr (static library) - RTL-SDR Blog fork
# Knows how to talk to the RTL2832U chip and its tuner chips. Uses libusb.
# We only build the library part - not the command-line tools (rtl_fm etc.).
# ---------------------------------------------------------------------------
set(RTLSDR_DIR ${HIDEF_CORE}/external/rtl-sdr-blog)

add_library(rtlsdr STATIC
        ${RTLSDR_DIR}/src/librtlsdr.c       # main library (open, tune, read samples)
        ${RTLSDR_DIR}/src/tuner_e4k.c       # tuner chip drivers:
        ${RTLSDR_DIR}/src/tuner_fc0012.c
        ${RTLSDR_DIR}/src/tuner_fc0013.c
        ${RTLSDR_DIR}/src/tuner_fc2580.c
        ${RTLSDR_DIR}/src/tuner_r82xx.c)    # R820T / R828D (V3, V4, Nooelec)

# PUBLIC: rtl-sdr.h lives here, and our own code will #include it too.
target_include_directories(rtlsdr PUBLIC
        ${RTLSDR_DIR}/include)

# Tells rtl-sdr.h "this is a static library" (no DLL import/export markers).
target_compile_definitions(rtlsdr PUBLIC rtlsdr_STATIC)

# librtlsdr calls libusb, so it links our usb-1.0 library.
target_link_libraries(rtlsdr PUBLIC usb-1.0)

# ---------------------------------------------------------------------------
# FFTW 3.3.10 (static library, single precision = "fftw3f")
# Fast Fourier Transforms - nrsc5 uses these to pull the digital HD signal
# out of the raw radio samples. FFTW ships its own CMakeLists.txt, so we just
# set its options and include it with add_subdirectory().
# ---------------------------------------------------------------------------
# FFTW's options must be set as CACHE variables (with FORCE). FFTW's
# CMakeLists uses option(), and with its old cmake_minimum_required(3.0)
# option() would silently ignore plain set() variables.
set(ENABLE_FLOAT      ON  CACHE BOOL "FFTW: single precision (fftw3f)" FORCE)
set(BUILD_TESTS       OFF CACHE BOOL "FFTW: don't build test programs" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build static libraries"          FORCE)
# macOS port, build 79: an Intel Mac gets FFTW's SSE2 codelets - the Intel counterpart of the NEON
# ones below. SSE2 is part of every x86_64 processor (the compiler assumes it anyway), so no Mac is
# left out. Not AVX: FFTW's build then compiles its WHOLE library with -mavx, not only its AVX
# codelets; and nrsc5's FFTs are small (2048 points) - SSE2 does most of the good. Set both ways
# (FORCE), so a build folder used for one architecture and then the other gets it right; Mac only.
if (APPLE)
    if (CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
        set(ENABLE_SSE2 ON  CACHE BOOL "FFTW: SSE2 codelets (Intel Macs)" FORCE)
    else ()
        set(ENABLE_SSE2 OFF CACHE BOOL "FFTW: SSE2 codelets (Intel Macs)" FORCE)
    endif ()
endif ()

# macOS port, step 1a: CMake 4 refuses projects whose cmake_minimum_required is below 3.5 -
# FFTW asks for 3.0 - unless told which policies to assume. Android's CMake (3.22) doesn't
# know this setting and never gets here; on CMake 4 (Homebrew's, on the Mac) it applies to
# FFTW and FAAD2 below.
if (CMAKE_VERSION VERSION_GREATER_EQUAL 4.0)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif ()

# EXCLUDE_FROM_ALL = only build the parts something actually links to.
add_subdirectory(${HIDEF_CORE}/external/fftw ${CMAKE_CURRENT_BINARY_DIR}/external/fftw EXCLUDE_FROM_ALL)

# fftw3.h lives in fftw/api - make it visible to whoever links fftw3f (nrsc5).
# $<BUILD_INTERFACE:...> means "use this path while building". It's needed
# because FFTW's CMakeLists also sets up "install/export" rules, and CMake
# refuses to export a path that points inside the source folder.
target_include_directories(fftw3f PUBLIC
        $<BUILD_INTERFACE:${HIDEF_CORE}/external/fftw/api>)

# FFTW's NEON codelets (build 14). FFTW's own CMakeLists knows SSE2 and AVX but
# not NEON (its config.h.in leaves HAVE_NEON undefined, and the neon/ codelet
# folders are not in its source lists) - the autotools build (./configure
# --enable-neon) is what every Linux arm build uses. So the same two things are
# done here by hand: the codelet files are added to the fftw3f target, and
# HAVE_NEON=1 is defined for it (that also switches on simd-support/neon.c and
# the NEON entries in dft/conf.c and rdft/conf.c). simd-support/simd-neon.h
# needs the compiler's __ARM_NEON, which the arm64 target has by itself.
# (One line in core/external/fftw/simd-support/neon.c was changed for arm64 - see
# the note at the top of that file.)
if (HIDEF_NEON)
    file(GLOB fftw_neon_SOURCES
            ${HIDEF_CORE}/external/fftw/dft/simd/neon/*.c
            ${HIDEF_CORE}/external/fftw/rdft/simd/neon/*.c)
    target_sources(fftw3f PRIVATE ${fftw_neon_SOURCES})
    target_compile_definitions(fftw3f PRIVATE HAVE_NEON=1)
endif ()

# ---------------------------------------------------------------------------
# FAAD2 2.11.2 + nrsc5's HDC patch (static library "faad_hdc")
# AAC audio decoder. HD Radio uses a special AAC variant ("HDC"); the patch
# (core/external/nrsc5/support/faad2-hdc-support.patch, already applied to these
# sources) adds a "faad_hdc" library that can decode it.
# ---------------------------------------------------------------------------
set(FAAD_BUILD_CLI OFF CACHE BOOL "FAAD2: don't build the faad command-line tool" FORCE)

# FAAD2 notices it is inside another project ("bundled mode") and then builds
# static libraries and skips install rules. EXCLUDE_FROM_ALL = only faad_hdc
# gets built (not faad, faad_drm, faad_fixed...), because only it is linked.
add_subdirectory(${HIDEF_CORE}/external/faad2 ${CMAKE_CURRENT_BINARY_DIR}/external/faad2 EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# nrsc5 v3.2.0 (static library "nrsc5") - the HD Radio decoder itself
# We build only the library files (not main.c/log.c = the command-line tool).
# nrsc5's own build generates a config.h; we use our hand-written one in
# nrsc5-config/config.h instead (like libusb's android/config.h).
# ---------------------------------------------------------------------------
set(NRSC5_DIR ${HIDEF_CORE}/external/nrsc5)

add_library(nrsc5 STATIC
        ${NRSC5_DIR}/src/acquire.c       # find the HD signal
        ${NRSC5_DIR}/src/sync.c          # lock onto it
        ${NRSC5_DIR}/src/decode.c        # demodulate / de-interleave
        ${NRSC5_DIR}/src/frame.c         # split into audio & data frames
        ${NRSC5_DIR}/src/output.c        # audio (via FAAD2) + events
        ${NRSC5_DIR}/src/pids.c          # station name, etc.
        ${NRSC5_DIR}/src/here_images.c   # traffic/weather images
        ${NRSC5_DIR}/src/input.c         # takes our samples in
        ${NRSC5_DIR}/src/nrsc5.c         # the public nrsc5_... functions
        ${NRSC5_DIR}/src/rtltcp.c        # (network mode - not used, but nrsc5.c refers to it)
        ${NRSC5_DIR}/src/firdecim_q15.c  # filter
        ${NRSC5_DIR}/src/conv_dec.c      # error correction (Viterbi)
        ${NRSC5_DIR}/src/rs_init.c       # error correction (Reed-Solomon)
        ${NRSC5_DIR}/src/rs_decode.c
        ${NRSC5_DIR}/src/unicode.c       # text conversion
        ${NRSC5_DIR}/src/strndup.c)

# nrsc5 is written in C11 with GNU extensions (= -std=gnu11).
set_target_properties(nrsc5 PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_compile_definitions(nrsc5 PRIVATE _GNU_SOURCE HAVE_FAAD2)
# nrsc5's NEON paths (build 14): HAVE_NEON is what nrsc5's own build defines with
# its USE_NEON option (see the NEON note at the top). The flags nrsc5 adds with it
# (-mcpu=cortex-a7 -mfpu=neon-vfpv4) are 32-bit ARM flags and are NOT used - on
# arm64 NEON is always there.
if (HIDEF_NEON)
    target_compile_definitions(nrsc5 PRIVATE HAVE_NEON)
endif ()

target_include_directories(nrsc5
        PRIVATE ${HIDEF_CORE}/nrsc5-config   # our config.h
                ${NRSC5_DIR}/src
        PUBLIC  ${NRSC5_DIR}/include)                      # nrsc5.h (for our code)

# nrsc5 uses FAAD2 (audio), FFTW (math), librtlsdr (headers/API) and libm.
target_link_libraries(nrsc5 PUBLIC faad_hdc fftw3f rtlsdr m)

# ---------------------------------------------------------------------------
# The version (macOS port, the version step): VERSION and BUILD from version.properties at the
# top of the repo, into a generated header for the engine (hidef_version()). A header rather
# than -D flags, so raising the build number changes no compile command. CMake runs again by
# itself when version.properties changes; the header is rewritten only when the numbers do.
# ---------------------------------------------------------------------------
set(HIDEF_VERSION_FILE ${HIDEF_CORE}/../version.properties)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${HIDEF_VERSION_FILE})
file(STRINGS ${HIDEF_VERSION_FILE} HIDEF_VERSION REGEX "^VERSION=")
file(STRINGS ${HIDEF_VERSION_FILE} HIDEF_BUILD REGEX "^BUILD=")
string(REGEX REPLACE "^VERSION=" "" HIDEF_VERSION "${HIDEF_VERSION}")
string(REGEX REPLACE "^BUILD=" "" HIDEF_BUILD "${HIDEF_BUILD}")
string(STRIP "${HIDEF_VERSION}" HIDEF_VERSION)      # (also a Windows checkout's CR)
string(STRIP "${HIDEF_BUILD}" HIDEF_BUILD)
if (NOT HIDEF_VERSION OR NOT HIDEF_BUILD MATCHES "^[0-9]+$")
    message(FATAL_ERROR "version.properties: VERSION / BUILD missing or wrong (${HIDEF_VERSION} / ${HIDEF_BUILD})")
endif ()
message(STATUS "HiDef Radio: version ${HIDEF_VERSION}, build ${HIDEF_BUILD}")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/hidef_version.h CONTENT
"// Generated by core/CMakeLists.txt from version.properties - don't edit.
#pragma once
#define HIDEF_VERSION \"@HIDEF_VERSION@\"
#define HIDEF_BUILD @HIDEF_BUILD@
#define HIDEF_BUILD_TEXT \"@HIDEF_BUILD@\"
" @ONLY)

# ---------------------------------------------------------------------------
# hidefcore (static library) - the engine: core/src/engine.cpp and the DSP headers next to it
# (0b-4; until then engine.cpp was compiled straight into the Android app's library).
# ---------------------------------------------------------------------------
add_library(hidefcore STATIC
        ${HIDEF_CORE}/src/engine.cpp)
# 1.5.2: the gain headers use C++17 (Android's compiler has it by default, Apple's doesn't).
target_compile_features(hidefcore PRIVATE cxx_std_17)

# PUBLIC: core/include holds engine.h, the engine's plain-C API ("hidef/engine.h") - for
# engine.cpp itself and for the app code that calls it (Android's jni.cpp, the Mac app).
target_include_directories(hidefcore PUBLIC
        ${HIDEF_CORE}/include)
# PRIVATE: the generated hidef_version.h (above) - only engine.cpp needs it.
target_include_directories(hidefcore PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/generated)

# The engine calls all five libraries (nrsc5 brings FAAD2 and FFTW along anyway; they are
# listed in the order the Android app linked them until 0b-4).
target_link_libraries(hidefcore PUBLIC
        nrsc5       # nrsc5 HD Radio decoder (static) - Milestone 5
        rtlsdr      # librtlsdr (static) - which brings in usb-1.0
        usb-1.0     # libusb (static)
        fftw3f      # FFTW single precision (static) - Milestone 5
        faad_hdc)   # FAAD2 with HD Radio (HDC) support (static) - Milestone 5

# On Android the engine logs to Logcat (log.hpp), which needs Android's log library.
if (ANDROID)
    target_link_libraries(hidefcore PUBLIC log)
endif ()

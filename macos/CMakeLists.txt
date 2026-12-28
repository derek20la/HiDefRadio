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
# set before project(). Build 79: -DCMAKE_OSX_ARCHITECTURES=x86_64 on the command line builds the
# Intel half (core/CMakeLists.txt then leaves NEON out and gives FFTW its SSE2 codelets); the beta's
# universal app is the two builds joined (macos/build/ stays the everyday Apple silicon build).
set(CMAKE_OSX_ARCHITECTURES arm64 CACHE STRING "The Mac's processor type to build for")
# Step 2b-2: the oldest macOS the app (and so everything here) is built for - 14 (Sonoma), for
# SwiftUI's @Observable. Also set before project(); "if not set", because CMake keeps an empty
# one in an existing build folder's cache - and -D... on the command line still wins.
if (NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0 CACHE STRING "The oldest macOS to run on" FORCE)
endif()
# Build 79: CMake passes CMAKE_OSX_ARCHITECTURES to C and C++ (-arch) but not to Swift, which went on
# building for this Mac (arm64) - the Intel app's link then found every engine file "x86_64, required
# arm64". So for the Intel half, Swift's target is named here (before project(), which looks at it).
if (CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64" AND NOT CMAKE_Swift_COMPILER_TARGET)
    set(CMAKE_Swift_COMPILER_TARGET x86_64-apple-macosx${CMAKE_OSX_DEPLOYMENT_TARGET})
endif()

# Swift (step 2b-2): the SwiftUI app. CMake builds it only with the Ninja generator (2b-0).
# With CMake's newer Swift rules (policy CMP0157, CMake 3.29+; read when Swift is enabled, so set
# here): compiling and linking are separate steps. With the old ones, Ninja's dependency file
# (HiDefRadio.d) landed inside the app bundle next to the program, and codesign refused it.
if (POLICY CMP0157)
    cmake_policy(SET CMP0157 NEW)
endif()
project(hidefradio_mac C CXX Swift)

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
# 2f: + audio/aacwriter.cpp, recording what you hear as AAC (aacwriter.h), fed by macaudio's tap.
add_library(macaudio STATIC audio/macaudio.cpp audio/aacwriter.cpp)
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

# Step 2b-2: the SwiftUI app, HiDefRadio.app (app/; HiDefRadioApp.swift lists its files).
#   - Swift 6 language mode (its strict checks of what runs on which thread);
#   - Swift sees engine.h and macaudio.h as the module CHidef (app/CHidef/module.modulemap);
#   - Info.plist from app/Info.plist.in, the version and build from version.properties - read
#     here from core/CMakeLists.txt's own variables, so core/ needs no change;
#   - ad-hoc signed after every build ("codesign -s -"): enough to run on this Mac, not notarized.
# It links macaudio (which brings the engine); Swift's linker adds the C++ library they need.
get_directory_property(HIDEF_VERSION DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../core DEFINITION HIDEF_VERSION)
get_directory_property(HIDEF_BUILD DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../core DEFINITION HIDEF_BUILD)
# Step 2c: the built-in FCC station list - the Android app's own two files (so git keeps ONE copy;
# tools/fcc/make_stations.py makes them), copied into the bundle as
# Contents/Resources/stations/fm.txt and am.txt, where Stations.swift reads them. Listed below as
# sources of the app, so CMake copies them again whenever they change.
set(HIDEF_STATION_FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/assets/stations/fm.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/assets/stations/am.txt)
set_source_files_properties(${HIDEF_STATION_FILES} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/stations)
# Build 56: the VFD's LED font, the Android app's own DSEG7 Classic Bold (again one copy in git),
# into Contents/Resources/fonts/ (Info.plist's ATSApplicationFontsPath registers it), and its SIL
# Open Font License, which must travel with the font, into Contents/Resources/licenses/.
set(HIDEF_FONT_FILES ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/res/font/dseg7_classic_bold.ttf)
set_source_files_properties(${HIDEF_FONT_FILES} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/fonts)
# Build 73: and the rest of Settings > About's license texts - Android's own GPL v3 / v2 and LGPL
# v2.1 files (one copy in git), and the Mac's own credits and notices (app/NOTICES.txt: Android's
# without the Android libraries). Settings reads them from Contents/Resources/licenses/.
set(HIDEF_LICENSE_FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/assets/licenses/DSEG-LICENSE.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/assets/licenses/GPL-3.0.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/assets/licenses/GPL-2.0.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/assets/licenses/LGPL-2.1.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/app/NOTICES.txt)
set_source_files_properties(${HIDEF_LICENSE_FILES} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/licenses)
# Build 62: the app icon - Android's, as an Icon Composer document (app/AppIcon.icon, made from
# Android's vector drawables by tools/icon/make_mac_icon.py). Xcode's asset compiler, actool,
# turns it into BOTH formats: Assets.car (macOS 26 and later - the glass edge, the dark and the
# tinted looks) and AppIcon.icns (its own flat copy for macOS 14 and 15, which can't read the new
# format); Info.plist names both (CFBundleIconName / CFBundleIconFile = AppIcon). actool reads
# .icon documents from Xcode 26 on - checked here, so an older Xcode stops with a clear message.
execute_process(COMMAND xcrun actool --version OUTPUT_VARIABLE HIDEF_ACTOOL_VERSION ERROR_QUIET)
string(REGEX MATCH "<key>short-bundle-version</key>[^<]*<string>([0-9]+)" _ "${HIDEF_ACTOOL_VERSION}")
if (NOT CMAKE_MATCH_1 OR CMAKE_MATCH_1 LESS 26)
    message(FATAL_ERROR "The app icon (app/AppIcon.icon) needs Xcode 26 or later's actool "
                        "(found: '${CMAKE_MATCH_1}'). Install a newer Xcode, or xcode-select it.")
endif()
set(HIDEF_ICON_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/app/AppIcon.icon)
set(HIDEF_ICON_DIR ${CMAKE_CURRENT_BINARY_DIR}/appicon)
set(HIDEF_ICON_FILES ${HIDEF_ICON_DIR}/Assets.car ${HIDEF_ICON_DIR}/AppIcon.icns)
add_custom_command(
        OUTPUT ${HIDEF_ICON_FILES}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${HIDEF_ICON_DIR}
        COMMAND xcrun actool ${HIDEF_ICON_SOURCE} --compile ${HIDEF_ICON_DIR}
                --platform macosx --minimum-deployment-target ${CMAKE_OSX_DEPLOYMENT_TARGET}
                --app-icon AppIcon --output-partial-info-plist ${HIDEF_ICON_DIR}/partial.plist
                --output-format human-readable-text --warnings --errors
        DEPENDS ${HIDEF_ICON_SOURCE}/icon.json ${HIDEF_ICON_SOURCE}/Assets/hd.svg
        COMMENT "actool: the app icon (Assets.car + AppIcon.icns)"
        VERBATIM)
set_source_files_properties(${HIDEF_ICON_FILES} PROPERTIES GENERATED TRUE MACOSX_PACKAGE_LOCATION Resources)
# Gain test 1.5.2 (dev branch): -DHIDEF_DEV=ON builds "HiDef Radio dev" - its own name, bundle id
# (so its own settings and remembered gains) and file, HiDefRadio-dev.app, so it sits beside the
# released beta. Android's twin is the debug build (id ...hidefradio.debug, version "-dev").
option(HIDEF_DEV "Build the dev app, HiDef Radio dev, beside the release" OFF)
if (HIDEF_DEV)
    set(HIDEF_APP_NAME "HiDef Radio dev")
    set(HIDEF_APP_ID io.github.derek20la.hidefradio.mac.dev)
    set(HIDEF_APP_FILE HiDefRadio-dev)
    set(HIDEF_APP_VERSION "${HIDEF_VERSION}-dev")
else()
    set(HIDEF_APP_NAME "HiDef Radio")
    set(HIDEF_APP_ID io.github.derek20la.hidefradio.mac)
    set(HIDEF_APP_FILE HiDefRadio)
    set(HIDEF_APP_VERSION "${HIDEF_VERSION}")
endif()
add_executable(HiDefRadio MACOSX_BUNDLE
        app/HiDefRadioApp.swift
        app/Radio.swift
        app/Signal.swift
        app/AnalogButton.swift
        app/Details.swift
        app/RadioView.swift
        app/SettingsView.swift
        app/GainMemory.swift
        app/Stations.swift
        app/LogoCache.swift
        app/Favorite.swift
        app/Favorites.swift
        app/ProgramWish.swift
        app/NowPlaying.swift
        app/Recorder.swift
        app/SweepWindow.swift
        app/DebugWindow.swift
        app/ProgramNames.swift
        app/AboutView.swift
        app/FmBand.swift
        app/LocalNetwork.swift
        app/RecentServers.swift
        ${HIDEF_STATION_FILES}
        ${HIDEF_FONT_FILES}
        ${HIDEF_LICENSE_FILES}
        ${HIDEF_ICON_FILES})
set_target_properties(HiDefRadio PROPERTIES
        Swift_LANGUAGE_VERSION 6
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/app/Info.plist.in
        OUTPUT_NAME ${HIDEF_APP_FILE}
        MACOSX_BUNDLE_BUNDLE_NAME "${HIDEF_APP_NAME}"
        MACOSX_BUNDLE_GUI_IDENTIFIER ${HIDEF_APP_ID}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${HIDEF_APP_VERSION}
        MACOSX_BUNDLE_BUNDLE_VERSION ${HIDEF_BUILD})
target_include_directories(HiDefRadio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/app/CHidef)
# P3 line (dev branch, 2026-12-11): the Swift code sees the dev build as #if HIDEF_DEV (the P3 and
# AM MER rows of the signal details are shown only there).
if (HIDEF_DEV)
    target_compile_options(HiDefRadio PRIVATE $<$<COMPILE_LANGUAGE:Swift>:-DHIDEF_DEV>)
endif()
target_link_libraries(HiDefRadio PRIVATE macaudio)
add_custom_command(TARGET HiDefRadio POST_BUILD
        COMMAND codesign --force --sign - $<TARGET_BUNDLE_DIR:HiDefRadio>
        COMMENT "Ad-hoc signing ${HIDEF_APP_FILE}.app"
        VERBATIM)

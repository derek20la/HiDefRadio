// log.hpp - the engine's logging, on every platform (macOS port, step 0b-3).
//
// On Android: Logcat (__android_log_print), exactly as before 0b-3 - after the preprocessor, the
// code Android compiles is the same.
// Everywhere else (the Mac app, the desktop harness, Linux): the message on stderr, one line
// each, with no tag - word for word what the harness printed before 0b-3 (build.sh wrote a
// stand-in android/log.h doing just this), so the harness's logs (regress.sh's .err files) stay
// the same.
//
//   HIDEF_LOGI(tag, fmt, ...)   information
//   HIDEF_LOGE(tag, fmt, ...)   errors
//
// engine.cpp, iqsource_tcp.hpp and iqsource_usb.hpp keep their own short names on top of these
// (LOGI / LOGE, IQ_TCP_LOGI ..., IQ_USB_LOGI ...), all with the tag "HiDefRadio-native".
#pragma once

#if defined(__ANDROID__)

#include <android/log.h>
#define HIDEF_LOGI(tag, ...) __android_log_print(ANDROID_LOG_INFO,  tag, __VA_ARGS__)
#define HIDEF_LOGE(tag, ...) __android_log_print(ANDROID_LOG_ERROR, tag, __VA_ARGS__)

#else

#include <cstdio>
// Two writes, as the harness's stand-in made them. (A line from another thread could in theory
// land between the two; on the Mac that only changes how the log looks.) The tag is not printed.
#define HIDEF_LOGI(tag, ...) (fprintf(stderr, __VA_ARGS__), fprintf(stderr, "\n"))
#define HIDEF_LOGE(tag, ...) HIDEF_LOGI(tag, __VA_ARGS__)

#endif

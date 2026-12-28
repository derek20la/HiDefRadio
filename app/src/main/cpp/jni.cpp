// jni.cpp - the Android app's door into the engine (macOS port, step 0b).
//
// Until 0b the JNI functions Kotlin calls (RadioEngine.kt's `external fun xyzNative`) were
// written straight into the engine (core/src/engine.cpp, then called native-lib.cpp). Since 0b
// the engine is plain C++ behind a plain-C API, core/include/hidef/engine.h, which the Mac app
// shares - and this file is the only place that knows about Java. Each function below has
// exactly the name, arguments and result Kotlin has always used, and only turns Java types
// into C ones and back:
//   - a Java String in -> UTF-8 (JNI's GetStringUTFChars, as the engine always got it);
//   - text out         -> the engine's malloc'd UTF-8 -> a Java String, then hidef_free(). The
//                         three calls that carry station text (status, programs, signal) go
//                         through toJString (9b: safe for any character); the others through
//                         NewStringUTF - exactly as each one did before 0b;
//   - arrays           -> new Java arrays with the same contents as before (null where it
//                         was null: no picture, nothing ended).
// So Kotlin sees exactly what it saw before. tools/harness proves it: in 0b-1 the harness still
// calls these functions, with its own fake JNIEnv, and regress.sh must stay IDENTICAL.
//
// No engine logic belongs here: if something needs deciding, it goes into engine.cpp, so the
// Mac app gets it too. The comments on what each call does are in engine.h.
#include <jni.h>
#include <string>
#include <vector>
#include "hidef/engine.h"

// The exported name Kotlin looks for: Java_<package>_<class>_<method>, with C linkage.
#define JNI_FN(type, name) \
    extern "C" JNIEXPORT type JNICALL Java_io_github_derek20la_hidefradio_RadioEngine_##name

static_assert(sizeof(jint) == sizeof(int), "jint and int must match (gain steps are copied as they are)");
static_assert(sizeof(jshort) == sizeof(int16_t), "jshort and int16_t must match (audio is copied as it is)");

// ---- helpers ------------------------------------------------------------------------------------

// 9b: text from the station (song titles, names) -> a Java String, safely.
// JNI's NewStringUTF() crashes the app (in debug builds) on characters it
// doesn't expect, e.g. an emoji in a song title or a broken byte. So we decode
// the UTF-8 ourselves into UTF-16 (what Java strings use) and replace anything
// broken with "?". (0b: moved here from the engine unchanged.)
static jstring toJString(JNIEnv *env, const std::string &s) {
    std::u16string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp;
        int extra;
        if (c < 0x80)              { cp = c;        extra = 0; }
        else if ((c >> 5) == 0x06) { cp = c & 0x1F; extra = 1; }
        else if ((c >> 4) == 0x0E) { cp = c & 0x0F; extra = 2; }
        else if ((c >> 3) == 0x1E) { cp = c & 0x07; extra = 3; }
        else { out += u'?'; i++; continue; }            // not a valid first byte
        bool ok = true;                                  // check the continuation bytes
        for (int k = 1; k <= extra; k++) {
            if (i + k >= s.size() || ((unsigned char)s[i + k] >> 6) != 0x02) { ok = false; break; }
            cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
        }
        if (!ok || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { out += u'?'; i++; continue; }
        if (cp >= 0x10000) {                             // e.g. emoji: needs two UTF-16 units
            cp -= 0x10000;
            out += (char16_t)(0xD800 + (cp >> 10));
            out += (char16_t)(0xDC00 + (cp & 0x3FF));
        } else {
            out += (char16_t)cp;
        }
        i += extra + 1;
    }
    return env->NewString(reinterpret_cast<const jchar *>(out.data()), (jsize)out.size());
}

// The engine's text (the engine's own words: reports, the speed test) -> a Java String with
// NewStringUTF, as these calls always made it; then the engine's copy is freed. NULL (the
// engine ran out of memory) -> "".
static jstring plainText(JNIEnv *env, char *text) {
    jstring s = env->NewStringUTF(text != nullptr ? text : "");
    hidef_free(text);
    return s;
}

// The engine's text that carries station text (names, songs) -> a Java String via toJString.
static jstring stationText(JNIEnv *env, char *text) {
    jstring s = toJString(env, text != nullptr ? std::string(text) : std::string());
    hidef_free(text);
    return s;
}

// A Java String -> UTF-8 in *out. false = there was no string (null), or JNI couldn't read it.
static bool fromJString(JNIEnv *env, jstring js, std::string *out) {
    if (js == nullptr) return false;
    const char *text = env->GetStringUTFChars(js, nullptr);
    if (text == nullptr) return false;
    *out = text;
    env->ReleaseStringUTFChars(js, text);
    return true;
}

// Two numbers -> a new Java long[2] (the IQ recorder's results).
static jlongArray longPair(JNIEnv *env, const int64_t v[2]) {
    const jlong values[2] = { (jlong)v[0], (jlong)v[1] };
    jlongArray a = env->NewLongArray(2);
    if (a != nullptr) env->SetLongArrayRegion(a, 0, 2, values);
    return a;
}

// A picture from the engine -> a new Java byte[] (null if there's none); the engine's copy is
// freed.
static jbyteArray pictureBytes(JNIEnv *env, uint8_t *bytes, int size) {
    jbyteArray arr = nullptr;
    if (bytes != nullptr && size > 0) {
        arr = env->NewByteArray((jsize)size);
        if (arr != nullptr) env->SetByteArrayRegion(arr, 0, (jsize)size, reinterpret_cast<const jbyte *>(bytes));
    }
    hidef_free(bytes);
    return arr;
}

static inline jboolean toJBool(bool b) { return b ? JNI_TRUE : JNI_FALSE; }

// ---- the 44 functions, in RadioEngine.kt's names ------------------------------------------------

JNI_FN(jstring, stringFromJNI)(JNIEnv *env, jobject) { return plainText(env, hidef_hello()); }

// the sample source
JNI_FN(jstring, openDongleNative)(JNIEnv *env, jobject, jint fd) {
    return plainText(env, hidef_open_usb_fd((int)fd));
}
JNI_FN(jstring, openTcpNative)(JNIEnv *env, jobject, jstring host, jint port, jint turn) {
    std::string h;                                       // stays "" if there was no host
    fromJString(env, host, &h);
    return plainText(env, hidef_open_tcp(h.c_str(), (int)port, (int)turn));
}
JNI_FN(jint, cancelOpenNative)(JNIEnv *, jobject) { return hidef_cancel_open(); }
JNI_FN(void, closeDongleNative)(JNIEnv *, jobject) { hidef_close_dongle(); }
JNI_FN(jboolean, isDongleOpenNative)(JNIEnv *, jobject) { return toJBool(hidef_is_dongle_open()); }

// the stream
JNI_FN(jstring, startStreamNative)(JNIEnv *env, jobject, jint freqHz, jint gainTenthsDb,
                                   jintArray remembered) {
    // remembered: GainRecord.toInts() - hidef_gain_record's 8 ints in its order; null = none
    hidef_gain_record rec{};
    jint v[8];
    const bool has = remembered != nullptr && env->GetArrayLength(remembered) == 8;
    if (has) {
        env->GetIntArrayRegion(remembered, 0, 8, v);
        rec = { (int)v[0], (int)v[1], (int)v[2], (int)v[3], (int)v[4], (int)v[5], (int)v[6], (int)v[7] };
    }
    return plainText(env, hidef_start_stream((int)freqHz, (int)gainTenthsDb, has ? &rec : nullptr));
}
JNI_FN(void, stopStreamNative)(JNIEnv *, jobject) { hidef_stop_stream(); }
JNI_FN(jboolean, isStreamingNative)(JNIEnv *, jobject) { return toJBool(hidef_is_streaming()); }
JNI_FN(jlong, getStreamBytesNative)(JNIEnv *, jobject) { return (jlong)hidef_get_stream_bytes(); }
JNI_FN(jfloat, getSignalLevelNative)(JNIEnv *, jobject) { return (jfloat)hidef_get_signal_level(); }
JNI_FN(jstring, getStatusNative)(JNIEnv *env, jobject) { return stationText(env, hidef_get_status()); }
JNI_FN(jstring, getProgramsNative)(JNIEnv *env, jobject) { return stationText(env, hidef_get_programs()); }
JNI_FN(jstring, getSignalNative)(JNIEnv *env, jobject) { return stationText(env, hidef_get_signal()); }

// programs, audio and the blend
JNI_FN(void, setProgramNative)(JNIEnv *, jobject, jint program) { hidef_set_program((int)program); }
JNI_FN(jboolean, selectAnalogNative)(JNIEnv *, jobject) { return toJBool(hidef_select_analog()); }   // 1.5.2
JNI_FN(jint, getProgramNative)(JNIEnv *, jobject) { return (jint)hidef_get_program(); }

JNI_FN(jint, readAudioNative)(JNIEnv *env, jobject, jshortArray out, jint timeoutMs) {
    const jsize capacity = env->GetArrayLength(out);
    static thread_local std::vector<int16_t> buf;       // reused between calls (no re-allocating)
    if ((jsize)buf.size() < capacity) buf.resize((size_t)capacity);
    const int n = hidef_read_audio(buf.data(), (int)capacity, (int)timeoutMs);
    // Copy into the Kotlin array here, outside the engine's lock (keeps the lock short).
    if (n > 0) env->SetShortArrayRegion(out, 0, (jsize)n, reinterpret_cast<const jshort *>(buf.data()));
    return (jint)n;
}
JNI_FN(jint, getAudioBufferedNative)(JNIEnv *, jobject) { return (jint)hidef_get_audio_buffered(); }
JNI_FN(jlong, getAudioDroppedNative)(JNIEnv *, jobject) { return (jlong)hidef_get_audio_dropped(); }

JNI_FN(void, setAudioSourceNative)(JNIEnv *, jobject, jint source) { hidef_set_audio_source((int)source); }
JNI_FN(void, setBlendUnmatchedNative)(JNIEnv *, jobject, jboolean playHd) {
    hidef_set_blend_unmatched(playHd == JNI_TRUE);
}
JNI_FN(void, setStereoModeNative)(JNIEnv *, jobject, jint mode) { hidef_set_stereo_mode((int)mode); }
JNI_FN(void, setDeemphasisNative)(JNIEnv *, jobject, jint us) { hidef_set_deemphasis((int)us); }
JNI_FN(void, setEnhancedAudioNative)(JNIEnv *, jobject, jboolean on) { hidef_set_enhanced_audio(on == JNI_TRUE); }
JNI_FN(void, setAmBandwidthNative)(JNIEnv *, jobject, jint hz) { hidef_set_am_bandwidth((int)hz); }
JNI_FN(void, setAmDeemphasisNative)(JNIEnv *, jobject, jboolean on) { hidef_set_am_deemphasis(on == JNI_TRUE); }
JNI_FN(jint, measureAlignmentNative)(JNIEnv *, jobject) { return (jint)hidef_measure_alignment(); }

// the station's identity
JNI_FN(void, setChannelCallsNative)(JNIEnv *env, jobject, jstring calls, jboolean known) {
    std::string list;
    const bool have = fromJString(env, calls, &list);   // null -> NULL: no list, as before
    hidef_set_channel_calls(have ? list.c_str() : nullptr, known == JNI_TRUE);
}
JNI_FN(void, setHdOwnerNative)(JNIEnv *env, jobject, jstring name, jint pi) {
    std::string owner;
    const bool have = fromJString(env, name, &owner);
    hidef_set_hd_owner(have ? owner.c_str() : nullptr, (int)pi);
}

// gain
JNI_FN(jint, setGainNative)(JNIEnv *, jobject, jint gainTenthsDb) { return (jint)hidef_set_gain((int)gainTenthsDb); }
JNI_FN(jint, setAutoGainNative)(JNIEnv *, jobject, jint gainTenthsDb) {
    return (jint)hidef_set_auto_gain((int)gainTenthsDb);
}
JNI_FN(jfloat, takePeakMaxNative)(JNIEnv *, jobject) { return (jfloat)hidef_take_peak_max(); }
JNI_FN(jintArray, getGainStepsNative)(JNIEnv *env, jobject) {
    int count = 0;
    int *steps = hidef_get_gain_steps(&count);
    jintArray out = env->NewIntArray((jsize)count);     // an empty array when there are none, as before
    if (out != nullptr && count > 0) env->SetIntArrayRegion(out, 0, (jsize)count, reinterpret_cast<const jint *>(steps));
    hidef_free(steps);
    return out;
}
// macOS port 2a-2: the gain watchdog, in the engine now. Its answer (hidef_gain_watch) goes to
// Kotlin as a DoubleArray in THIS order - GainWatch.kt reads it by the same numbers. A double
// carries every int, float and millisecond time exactly; true / false = 1 / 0.
JNI_FN(jdoubleArray, watchGainNative)(JNIEnv *env, jobject, jlong nowMs) {
    hidef_gain_watch w;
    hidef_watch_gain((int64_t)nowMs, &w);
    const jdouble v[] = {
        (jdouble)w.action,                                                   //  0
        (jdouble)w.fromTenths, (jdouble)w.toTenths, (jdouble)w.why,          //  1  2  3
        (jdouble)w.peakDbfs, (jdouble)w.merLower, (jdouble)w.merUpper,       //  4  5  6
        (jdouble)w.ber,                                                      //  7
        w.remember ? 1.0 : 0.0, (jdouble)w.freqHz,                           //  8  9
        (jdouble)w.downs, (jdouble)w.ups,                                    // 10 11
        (jdouble)w.lastFromTenths, (jdouble)w.lastToTenths,                  // 12 13
        (jdouble)w.lastAtMs,                                                 // 14
        (jdouble)w.tries, (jdouble)w.kept, (jdouble)w.tryingToTenths,        // 15 16 17
        w.walking ? 1.0 : 0.0, w.berTrying ? 1.0 : 0.0,                      // 18 19
        (jdouble)w.record.version, (jdouble)w.record.gain,                   // 20 21  the record: 20 to 27,
        (jdouble)w.record.car, (jdouble)w.record.rms, (jdouble)w.record.snr, // 22 23 24  in GainRecord's order
        (jdouble)w.record.clipHi, (jdouble)w.record.knee, (jdouble)w.record.hasHd,   // 25 26 27
    };
    const jsize n = (jsize)(sizeof v / sizeof v[0]);
    jdoubleArray out = env->NewDoubleArray(n);
    if (out != nullptr) env->SetDoubleArrayRegion(out, 0, n, v);
    return out;
}

// 1.5.2 (build 89): the gain log (engine.h). The header carries the station's name: toJString.
JNI_FN(jlong, clockMsNative)(JNIEnv *, jobject) { return (jlong)hidef_clock_ms(); }
JNI_FN(jstring, gainLogHeaderNative)(JNIEnv *env, jobject, jint freqHz, jstring station, jint program, jstring what) {
    std::string st, wh;
    fromJString(env, station, &st);
    fromJString(env, what, &wh);
    return stationText(env, hidef_gain_log_header((int)freqHz, st.c_str(), (int)program, wh.c_str()));
}
JNI_FN(jstring, gainLogTakeNative)(JNIEnv *env, jobject, jlong startMs) {
    char *text = hidef_gain_log_take((int64_t)startMs);
    if (text == nullptr) return nullptr;                // nothing new
    return plainText(env, text);
}

// pictures
JNI_FN(jint, getPictureGenNative)(JNIEnv *, jobject) { return (jint)hidef_get_picture_gen(); }
JNI_FN(jbyteArray, getLogoNative)(JNIEnv *env, jobject, jint program) {
    int size = 0;
    uint8_t *bytes = hidef_get_logo((int)program, &size);
    return pictureBytes(env, bytes, size);
}
JNI_FN(jbyteArray, getArtNative)(JNIEnv *env, jobject, jint program) {
    int size = 0;
    uint8_t *bytes = hidef_get_art((int)program, &size);
    return pictureBytes(env, bytes, size);
}

// the IQ recorder
JNI_FN(jint, startIqRecordNative)(JNIEnv *, jobject, jint fd, jint maxSeconds) {
    return (jint)hidef_start_iq_record((int)fd, (int)maxSeconds);
}
JNI_FN(void, stopIqRecordNative)(JNIEnv *, jobject) { hidef_stop_iq_record(); }
JNI_FN(jlongArray, getIqRecordNative)(JNIEnv *env, jobject) {
    int64_t v[2];
    hidef_get_iq_record(v);
    return longPair(env, v);
}
JNI_FN(jlongArray, takeIqRecordNative)(JNIEnv *env, jobject) {
    int64_t v[2];
    if (!hidef_take_iq_record(v)) return nullptr;       // null = nothing has ended
    return longPair(env, v);
}

// T3-pre (build 64): the gain sweep (engine.h hidef_sweep_...). The tick's answer goes to Kotlin as
// one text, a field per line in THIS order - RadioService.SweepTick reads it by the same order:
// action, running (1/0), step, steps, gainTenths, phase, secondsLeft, name, message - and (gain
// test 1.5.2, dev branch) otherTenths, logName.
JNI_FN(jlong, sweepBytesNeededNative)(JNIEnv *, jobject) { return (jlong)hidef_sweep_bytes_needed(); }
JNI_FN(jint, sweepStartNative)(JNIEnv *, jobject) { return (jint)hidef_sweep_start(); }
JNI_FN(jint, sweepFilesNative)(JNIEnv *, jobject, jint iqFd, jint csvFd) {
    return (jint)hidef_sweep_files((int)iqFd, (int)csvFd);
}
JNI_FN(jstring, sweepTickNative)(JNIEnv *env, jobject) {
    hidef_sweep_status s;
    hidef_sweep_tick(&s);
    char buf[400];
    snprintf(buf, sizeof buf, "%d\n%d\n%d\n%d\n%d\n%d\n%d\n%s\n%s\n%d\n%s", s.action, s.running ? 1 : 0, s.step,
             s.steps, s.gainTenths, s.phase, s.secondsLeft, s.name, s.message, s.otherTenths, s.logName);
    return toJString(env, buf);
}
JNI_FN(jboolean, sweepCancelNative)(JNIEnv *, jobject) { return hidef_sweep_cancel() ? JNI_TRUE : JNI_FALSE; }
// Gain test 1.5.2 (dev branch): the plans (engine.h HIDEF_SWEEP_PLAN_...) and the third file.
JNI_FN(jlong, sweepPlanBytesNative)(JNIEnv *, jobject, jint plan) { return (jlong)hidef_sweep_plan_bytes((int)plan); }
JNI_FN(jint, sweepPlanSecondsNative)(JNIEnv *, jobject, jint plan) { return (jint)hidef_sweep_plan_seconds((int)plan); }
JNI_FN(jint, sweepStartPlanNative)(JNIEnv *, jobject, jint plan) { return (jint)hidef_sweep_start_plan((int)plan); }
JNI_FN(jint, sweepFilesLogNative)(JNIEnv *, jobject, jint iqFd, jint csvFd, jint logFd) {
    return (jint)hidef_sweep_files_log((int)iqFd, (int)csvFd, (int)logFd);
}

// the speed test
JNI_FN(jint, startSpeedTestNative)(JNIEnv *, jobject) { return (jint)hidef_start_speed_test(); }
JNI_FN(jstring, getSpeedTestNative)(JNIEnv *env, jobject) { return plainText(env, hidef_get_speed_test()); }
JNI_FN(jboolean, isSpeedTestBusyNative)(JNIEnv *, jobject) { return toJBool(hidef_is_speed_test_busy()); }

// test switches (the harness calls these; Kotlin doesn't declare them)
JNI_FN(void, setClockCorrectionNative)(JNIEnv *, jobject, jboolean on) { hidef_set_clock_correction(on == JNI_TRUE); }
JNI_FN(void, setHdRestNative)(JNIEnv *, jobject, jboolean on) { hidef_set_hd_rest(on == JNI_TRUE); }
JNI_FN(void, setAmHoldNative)(JNIEnv *, jobject, jboolean on) { hidef_set_am_hold(on == JNI_TRUE); }

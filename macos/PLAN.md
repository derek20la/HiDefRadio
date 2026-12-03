# HiDef Radio for macOS: the plan

Branch `macos-port`. Apple Silicon first, shipped ad-hoc signed (no paid Apple developer
account). Test dongle: RTL-SDR Blog V4.

## Goal

A macOS version of HiDef Radio, built so that future engine updates reach **both** apps
without copying code:

- **One copy of the engine** (DSP, FM/AM demodulators, blend, C-QUAM, RDS, clock correction,
  source layer) in a shared `core/` folder. Both the Android CMake and the Mac CMake build from it.
- **A small plain-C API** (`engine.h`) between the core and each app. Android's JNI becomes a
  thin wrapper over it, and Swift calls the same functions.
- **Thin app shells:**
  - Android = JNI + USB file descriptor + AudioTrack + Kotlin UI.
  - Mac = dongle by index + Core Audio + SwiftUI.
- **One pin per dependency.** The nrsc5 fork and the RTL-SDR Blog librtlsdr are each pinned in
  ONE place, so updating either means changing one pin.
- **The test harness builds and runs on the Mac.**

The Android app's behaviour does not change at any step. Every refactor step is proven in two
ways: the harness output is bit-identical, and a debug build is tested on the phone.

## What the code looks like today (findings)

- `native-lib.cpp` (the engine plus its JNI entry points) and the DSP headers compile on
  Apple clang 21 **unchanged**. Only three things are missing on a Mac:
  1. `<jni.h>`: there is no JDK on the Mac. The engine uses only 12 JNI functions
     (NewStringUTF, NewString, GetStringUTFChars, ReleaseStringUTFChars, GetArrayLength,
     NewByteArray, NewIntArray, NewLongArray, Set{Byte,Int,Long,Short}ArrayRegion).
  2. `<android/log.h>`.
  3. Two calls that exist only on Linux: `sched_getcpu()` (the speed-test core read-out) and
     `MSG_NOSIGNAL` (`iqsource_tcp.hpp`, line 317).
- The source layer (`iqsource.hpp`) is already the right boundary. `iqsource_usb.hpp` opens the
  dongle with `rtlsdr_open_fd(fd)`. The vendored librtlsdr also has the normal
  `rtlsdr_open(index)`.
- The vendored libusb has the macOS backend (`os/darwin_usb.c`, `Xcode/config.h`).
- Some of the radio's behaviour lives in Kotlin and must be done by every shell:
  - `measureAlignmentNative()` every 2 s. The blend needs it.
  - The audio pull loop (`AudioPlayer.kt`): 0.25 s of pre-buffer, then reads with a 200 ms
    timeout, paced by a blocking write.
  - The gain watchdog (`GainKeeper.kt`, every 1 s).
- The harness (`tools/harness`) runs `native-lib.cpp` with a fake JNIEnv. Today it needs a
  JDK and Linux include paths, so it does not build on this Mac yet.
- The Android app is built on another machine (this Mac has no Android Studio or SDK).

## Target layout

```
core/                          ONE copy of the engine, built by both apps
  CMakeLists.txt               (0b) libusb (Linux or macOS backend), librtlsdr, FFTW+NEON, FAAD2, nrsc5, hidefcore
  include/hidef/engine.h       (0b) the plain-C API
  src/engine.cpp               native-lib.cpp without the JNI (0: moved, 0b: JNI removed, renamed)
  src/*.hpp                    (0) fmdemod, amdemod (C-QUAM), blend, aligner, drift, rds, stationid,
                                   hdsearch, gainscore, psstitch, iqrecord, vec4, iqsource*.hpp
  nrsc5-config/config.h        (0)
  external/                    (0) nrsc5, rtl-sdr-blog, faad2, fftw, libusb: the only copies
  external/PINS.md             (0b) one line per library: upstream, branch, commit, our patches
app/src/main/cpp/
  CMakeLists.txt               Android shell: builds core/ + jni.cpp (Gradle path unchanged)
  jni.cpp                      (0b) thin JNI wrappers: Kotlin names and arguments unchanged
macos/                         (1) Mac shell: dongle by index, Core Audio, later SwiftUI
tools/harness/                 builds from core/; from 0b it calls engine.h directly (no JNI, no JDK)
```

## Step 0a: the harness on the Mac (only `tools/harness/` changes)

- A harness-only `jni.h` covering the 12 functions above, so no JDK is needed.
- A Mac compatibility header passed to the compiler (`sched_getcpu`, `MSG_NOSIGNAL`).
  Defining `MSG_NOSIGNAL` as 0 is fine here, for the harness only. The real fix for the Mac
  build comes in 0b (see there).
- `build.sh` made to work on macOS.
- **`tools/harness/regress.sh`**: runs a fixed set of tests and prints a checksum for every
  output.
  - **Recordings stay outside the repo.** `regress.sh` reads them from the folder given as
    `RECORDINGS=...`, by default `"$HOME/Downloads/1260 AM/IQ"` (the path has a space, so
    it is always quoted). Reading `~/Downloads` is allowed for these files only. `*.cu8` is
    added to `.gitignore` as a safety net.
  - **Baseline recordings:**

    | File | What it covers |
    |---|---|
    | `1260-3.cu8` | AM HD (KMZT), run with `UNMATCHED=hd` |
    | `950AM_XEKA_11-21_1118.cu8` | AM HD; analog lags HD by 961 ms |
    | `kklq.cu8` | FM HD and the blend aligner |
    | `HiDefRadio_2026-11-16_17-43-35_103.5MHz_1488375sps.cu8` | FM HD (KOST) |
    | `HiDefRadio_2026-10-26_10-39-53_90.3MHz_1488375sps.cu8` | FM (Z90) |

    There is no real C-QUAM recording, so `amtest` covers C-QUAM.
  - **Recording runs**, in deterministic mode (`IQSTEP=1`, where the same input gives the same
    numbers every run):
    - HD only and Auto/blend on the files above;
    - "Analog only" on one FM file (KOST, so the forced analog path is tested on a station
      that also has HD; Z90 already covers analog in Auto);
    - a program switch, mono, clock correction off and auto-gain;
    - an IQ recording;
    - the rtl_tcp path.
  - **Stand-alone tests:** blendtest, drifttest, amtest, identtest, pstest, gaintest and
    searchtest.
  - **Comparison:** WAV files must match byte for byte. Text logs are compared with the
    real-clock timing fields removed.
- Run it on today's `main` code (6dbcf17) to get the **baseline**. The same script then proves
  every later step, and future engine updates too.
- **The baseline records how it was built:** the compiler version (`clang --version`) and the
  exact harness compile flags are saved with the checksums. Every later step uses the same
  compiler and flags, so a "not identical" result can only come from our changes.

## Step 0: the move (files only, no behaviour change)

- `git mv` the headers, `nrsc5-config/` and `external/` into `core/`, and `native-lib.cpp`
  into `core/src/`. `git mv` keeps each file's history.
- Only paths change:
  - the Android `CMakeLists.txt`;
  - harness `build.sh` and `objcheck.sh`, and `lrcheck/run.sh`;
  - README, the docs links and the path in `NOTICES.txt`.
- No code changes, and `build.gradle.kts` stays as it is.
- **Proof:**
  1. `regress.sh` output is identical to the baseline.
  2. The Android CMake finds all its files.
  3. A debug build is tested on the phone: push the branch, pull it on the Android machine,
     clean build.

## Step 0b: the C API (Android behaviour unchanged)

- **The split:** `native-lib.cpp` becomes `core/src/engine.cpp`, with plain C functions
  declared in `engine.h` (for example `hidef_open_usb_fd`, `hidef_open_usb_index`,
  `hidef_open_tcp`, `hidef_start`, `hidef_stop`, `hidef_read_audio`, `hidef_get_signal`,
  `hidef_set_program`, `hidef_measure_alignment`). `app/.../jni.cpp` becomes one-line
  wrappers with the same Kotlin function names, so no Kotlin changes.
- **Small core changes, all behind `#ifdef`, so the code Android compiles stays the same:**
  - a logging header (Logcat on Android, stderr on the Mac);
  - `UsbSource` gets an open-by-index next to open-by-fd, sharing the same describe text;
  - `sched_getcpu` and `MSG_NOSIGNAL` are only used on Linux and Android.
  - On the Mac, the rtl_tcp socket gets `SO_NOSIGPIPE` (macOS has no `MSG_NOSIGNAL`).
    Without it, the program is killed by SIGPIPE when an rtl_tcp server drops the
    connection.
- **CMake:** one `core/CMakeLists.txt` that both apps include.
- **Pins:** `core/external/PINS.md` plus `tools/vendor.sh <lib>`, which downloads the pinned
  version into `core/external/<lib>` so `git diff` shows exactly what changed. Updating a
  library then means changing one pin and running one command. (0b-5: vendor.sh reads the pin
  from PINS.md itself, so each pin is written in one place only, not on the command line.)
  - **Before switching any library to `vendor.sh`,** check that today's vendored copy
    matches what is being pinned. If it doesn't, the difference is saved as a patch file
    (`core/external/patches/<lib>.patch`) and listed in `PINS.md`.
  - nrsc5: check against `derek20la/nrsc5@9dff25a` (branch `hidef`).
  - librtlsdr: fork `rtlsdrblog/rtl-sdr-blog` to `derek20la/rtl-sdr-blog`, branch `hidef`,
    carrying the `rtlsdr_open_fd` patch, so both libraries are pinned the same way
    (approved). The `gh` command is shown to you before it runs; it will be
    `gh repo fork rtlsdrblog/rtl-sdr-blog --clone=false`.
  - FFTW is pinned to the official **3.3.10 release tarball and its SHA-256**, not a git
    commit: FFTW's git repo doesn't include the generated codelets.
  - FAAD2 2.11.2 and libusb 1.0.30 are pinned to their releases.
- **Harness:** it switches to calling `engine.h` directly, exactly as the Mac app will.
- **Proof:** `regress.sh` output identical, then another phone test.

### How 0b is done: five sub-steps (planned 2026-12-02)

**Found first (2026-12-02):**
- The engine exports 44 JNI functions, all `RadioEngine_...Native`. Kotlin declares 41 of them.
  The other 3 (`setClockCorrection`, `setHdRest`, `setAmHold`) are switches only the harness uses.
- JNI inside the engine: 31 `env->` calls, all inside the entry points except one helper (line 292)
  that builds a UTF-16 Java string (for text with characters `NewStringUTF` can't carry).
- The harness `#include`s `native-lib.cpp` and calls 29 entry points through its fake JNIEnv.
- Android-only code outside the entry points: the logging in `native-lib.cpp`, `iqsource_tcp.hpp`
  and `iqsource_usb.hpp`; `sched_getcpu` (2x, native-lib); `MSG_NOSIGNAL` (1x, iqsource_tcp).

**API choices:**
- One radio per process, as today: plain functions, no handle (`hidef_set_program(2)`, not
  `hidef_set_program(engine, 2)`). The engine's state is global now; a handle would mean changing
  code beyond the split. It can come later if ever needed.
- Names: `hidef_` + the Kotlin name in snake_case, without `Native`
  (`getSignalNative` -> `hidef_get_signal`, `openDongleNative(fd)` -> `hidef_open_usb_fd`).
- Plain C types only (`int`, `int64_t`, `float`, `const char *`), declared `extern "C"` in
  `core/include/hidef/engine.h`, so Swift can import it as it is.
- Text comes back as a UTF-8 string the engine allocates, and the caller frees it with
  `hidef_free()`: one call, no buffer size to guess (Swift: `defer { hidef_free(p) }`). `jni.cpp`
  turns it into the same Java string as today (`NewStringUTF`, or the UTF-16 helper where it is
  used today).
- Arrays: the IQ-record figures (two numbers) go into a buffer the caller passes; gain steps and
  logo / art bytes come back allocated, with their count, freed with `hidef_free()` (0b-1: gain
  steps too, since their number isn't fixed).
- `hidef_read_audio(int16_t *buf, int frames, int timeout_ms)` writes into the caller's buffer;
  `jni.cpp` copies it into the `ShortArray` as today.
- All 44 functions stay, the 3 harness switches included (the Mac CLI will use them too).

**The sub-steps.** Each one is its own commit (or two), with `regress.sh check` IDENTICAL after it
and, when it touches the Android build, a Mac `assembleDebug` with no warnings from our code.
1. **0b-1, the split.** First `git mv core/src/native-lib.cpp core/src/engine.cpp` alone (paths
   only, so git follows the history). Then the entry points become the `hidef_*` functions of
   `engine.h`, and the JNI code (the 31 `env->` calls and the UTF-16 helper) moves to
   `app/src/main/cpp/jni.cpp`: 44 wrappers with today's Kotlin names. The Android CMake builds
   `engine.cpp` + `jni.cpp`. The harness still goes through JNI (`apptest` builds `jni.cpp` +
   `engine.cpp` with its fake JNIEnv), so IDENTICAL proves the Android path: engine + wrappers =
   today's `native-lib.cpp`.
2. **0b-2, the harness on `engine.h`.** `apptest` calls the `hidef_*` functions directly, as the
   Mac app will. IDENTICAL proves the C API alone gives the same results.
3. **0b-3, the platform bits, behind `#ifdef` (the code Android compiles stays the same):** one
   logging header (Logcat on Android, stderr elsewhere) for all three files; `sched_getcpu` only
   on Linux / Android; `MSG_NOSIGNAL` there and `SO_NOSIGPIPE` on Apple; `UsbSource` gets
   open-by-index next to open-by-fd (`hidef_open_usb_index`, plus `hidef_list_dongles` for
   `--list`). The harness's `maccompat.h` is then no longer needed and goes.
4. **0b-4, `core/CMakeLists.txt`:** the libraries + the engine as one library, included by the
   Android CMake (and by the Mac CLI in step 1). Proof as in step 0: the Android compile commands
   are the same files with the same flags; plus IDENTICAL and the Mac APK.
5. **0b-5, the pins:** `PINS.md`, `tools/vendor.sh`, the check of each vendored copy against its
   pin (differences saved as patch files), the rtl-sdr-blog fork, and rtl-sdr-blog's two missing
   cmake files back. Every download and the `gh repo fork` command are shown and asked first.
   Proof: `git diff core/external` shows only the restored files; IDENTICAL; the Mac APK.

**Phone test, build 44, after 0b-5:** built on the MacBook (`versionCode` 44; the version stays
1.4.2) and installed with `adb` from the MacBook over the Lenovo's debug build. Installing without
uninstalling also proves the debug key. Checks: FM HD syncs and blends; AM HD, with "to analog"
staying at 0 through quick dips (the counter fix); a program switch; the licences screen. If the
phone is only at hand by the Lenovo, the Lenovo builds and installs it as before.

Pushes: after each sub-step, with Derek's OK.

## Step 1: the Mac command-line radio

```
hidefradio --list                 # dongles found (index, name, serial)
hidefradio 95.5                   # FM, HD Radio Auto (blend), HD1
hidefradio 1260k                  # AM (the V4's upconverter is handled by the driver)
  -d 0   -p 2   -s auto|hd|analog   -g auto|29.7   --tcp host:1234   -v
```

- **While it plays:** type a number and Enter to switch program, `f 101.1` to retune, `q` or
  Ctrl-C to quit. Quitting stops the stream and closes the dongle properly.
- **Status line once a second:** station, program, HD sync, blend state, MER/BER and gain.
- **Threads:** the same rules as on Android.
  - The main thread plays Kotlin's "engine thread": every control call, plus the 2 s
    alignment timer.
  - **The AudioQueue callback never blocks.** A separate pull thread does what
    `AudioPlayer.kt` does (0.25 s of pre-buffer, then the blocking read with its 200 ms
    timeout) and fills a ring buffer. The callback only copies from the ring, and plays
    silence when the ring is empty. Core Audio converts the engine's 44.1 kHz to the Mac's
    output rate.
  - SIGPIPE is ignored in the CLI as a second guard (the socket already has `SO_NOSIGPIPE`
    from 0b).
- **Build:** `macos/CMakeLists.txt` includes `core/` and links everything statically. 0b-4 left
  the macOS libusb backend for this step, where it can be tested: `os/darwin_usb.c` (+ the
  posix events / threads files), `Xcode/config.h`, and the frameworks below. Its top level must
  also keep `-O2` in Debug builds, as Android's does
  (Frameworks: IOKit, CoreFoundation, Security, AudioToolbox). No Homebrew libraries are
  needed at run time; the program depends only on Homebrew's cmake to build.
- **Left out of step 1:** the live gain watchdog (the auto-gain search at each tune still
  runs), remembered gain per station, the FCC call-letter list, logos and album art,
  recording.
- **Testing:**
  1. It builds with no warnings from our code.
  2. `--list` shows the V4.
  3. A local HD station syncs, the blend goes analog → HD, and the audio sounds clean.
  4. An analog-only station and an AM station play.
  5. Ctrl-C exits cleanly and the dongle opens again straight away.

### How step 1 is done (planned 2026-12-03)

**Found first:**
- libusb 1.0.30 has the macOS backend: `os/darwin_usb.c`, plus the same `events_posix.c` and
  `threads_posix.c` Android uses, and its own macOS config, `Xcode/config.h`.
- Homebrew's CMake 4.5 refuses FFTW's old `cmake_minimum_required(3.0)` without
  `CMAKE_POLICY_VERSION_MINIMUM=3.5` (found in step 0). Set inside `core/` only when CMake is 4
  or newer, so Android's CMake 3.22 sees no change.
- What the Android app does around the engine, which the CLI copies:
  - before every tune (RadioService.startStream): audio source, unmatched-HD rule, stereo mode,
    de-emphasis (75 us in the Americas), AM bandwidth, AM de-emphasis, the FCC call letters,
    the saved logo's owner - then `startStream` with the gain (and the remembered gain as hint);
  - the alignment watcher: `measureAlignment` every 2 s, on the control thread, only while
    streaming;
  - the audio loop (AudioPlayer.kt): wait for 0.25 s of audio, then `readAudio` of 4,096 values
    with a 200 ms timeout, each chunk written to an output that blocks while it is full;
  - AM is picked by the engine from the frequency (below `AM_BELOW_HZ`).

**The sub-steps** (each its own commit; `regress.sh check` and the Android build stay as they are,
since the engine itself doesn't change):
1. **1a, the macOS libusb backend in `core/CMakeLists.txt`** (and the CMake 4 policy line).
   Proof: the Android compile commands are unchanged (the 0b-4 comparison); `core/` alone
   configures and builds on the Mac with Apple clang, with no warnings from our code.
2. **1b, the command-line radio:** `macos/CMakeLists.txt` and `macos/cli/hidefradio.cpp`, built
   on `hidefcore` (static: nothing from Homebrew at run time).
   - `--list` = `hidef_list_dongles()`; then `hidef_open_usb_index(-d)` or `hidef_open_tcp`.
   - Settings: the app's defaults (read from Settings.kt when it is written), the Americas
     region; `-s`, `-p`, `-g` change source, program and gain. The FCC list and the saved
     logos are left out (none on the Mac yet), as PLAN says.
   - Threads, as on Android:
     - the main thread is the control thread: the tune sequence, typed commands (a number =
       program, `f 101.1` = retune in RadioService's order, `q` = quit), the 2 s alignment
       call, and the status line once a second (from `hidef_get_signal`: station, program,
       HD sync, blend state, MER / BER, gain);
     - a pull thread does AudioPlayer's loop into a ring buffer (about 0.5 s) and waits while
       the ring is full - the blocking write's job;
     - the AudioQueue callback (Core Audio's thread) only copies from the ring and plays
       silence when it is empty (counted as a gap): it never waits and never calls the engine.
       44.1 kHz 16-bit stereo; Core Audio converts to the Mac's own rate.
   - Ctrl-C and `q`: stop the stream, close the dongle, exit. SIGPIPE ignored (second guard).
     The engine's log lines (stderr) are shown with `-v` only.
3. **1c, the tests with the V4 on the MacBook** (Derek), as listed under "Testing" above:
   no warnings from our code; `--list` shows the V4; a local FM HD station syncs and blends
   analog -> HD with clean audio; an analog-only station; an AM station; a program switch and a
   retune; Ctrl-C, then the dongle opens again at once.

**Build numbers:** a Mac test build counts like a phone test (PLAN, "Version numbers"): the step 1
build that Derek tests takes the next number.

## Step 2: SwiftUI (later)

- A SwiftUI window based on the Android tablet two-pane layout, calling `engine.h` directly.
- The gain watchdog (`GainKeeper.kt`) moves into the core in its own step, proven with the
  existing `gainkeeperreplay` tests, so it isn't written twice (Kotlin and Swift).
- Later still: remembered gain, the FCC station list (`app/src/main/assets/stations`),
  logos and art.

### How step 2 is done (planned 2026-12-03)

Derek's order: the gain watchdog moves into the core first (2a), then the SwiftUI window (2b).

**Found first:** `GainKeeper.kt` is 771 lines (about 170 of explanation, 540 of logic, ~40 tuned
constants): a pure state machine - `restart(now)`, then `tick(now, gain, peak, locked, MER, ...)`
once a second, which returns a new gain or NO_CHANGE; `gainTrusted`, `stableForMs()`, `walking`,
`berTrying` and `tryingTo` are read by RadioService. RadioService.watchGain() (once a second, on
the main thread) takes the peak, reads the signal details, calls `tick`, applies a new gain with
`setAutoGainNative` on the engine thread, and tells GainMemory what to remember. The harness tests
it in Kotlin (`gainkeepertest.kt`, `gainkeeperreplay.kt`); `kotlinc` comes with Android Studio.

**2a-1, the port, proven decision for decision:**
- `core/src/gainkeeper.hpp`: GainKeeper.kt line by line in C++ (same constants, same state, same
  order of rules; its explanations carried over). Header-only, like the other DSP headers.
- The proof: a differential test. A small simulator (Python, tools/harness) plays a tuner and a
  station - peak and MER depend on the gain, the HD drops when overloaded or weak, AM and FM,
  BER, restarts - and drives two thin programs in lockstep: one with the Kotlin GainKeeper, one
  with the C++ one. Each tick goes to both; their answers and state (new gain, gainTrusted,
  stableForMs, walking, berTrying, tryingTo) must be identical, and the answer is fed back as the
  next gain. Thousands of seeded runs; the test also counts how often each rule fired, so we can
  see every rule was exercised. gainkeepertest.kt still passes against the Kotlin file.
- Nothing in the apps changes yet.

**2a-2, the engine runs it:**
- engine.h: `hidef_watch_gain(nowMs, &result)` - what RadioService.watchGain() does, inside the
  engine: take the peak, the same checks (auto gain, streaming), the tick with the engine's own
  readings (the same values Kotlin parsed from the signal details - checked), and apply a new
  gain. The result says what changed and why (for the log), and what the app may remember
  (gain + quality) - GainMemory's storage stays in each app. Plus `hidef_restart_gain_watch()`.
- Android: watchGain() calls it (a new JNI function); GainKeeper.kt goes (the harness keeps its
  history for the old comparisons). Phone test: the next build number; the log's "Gain watchdog"
  lines as before.
- Mac: hidefradio calls it every second - the live watchdog, left out of step 1.

**2b, the SwiftUI window** (planned in detail after 2a): an app bundle based on the Android tablet
two-pane layout, calling engine.h directly; the audio path from hidefradio (pull thread + ring +
AudioQueue) reused; ad-hoc signed. Later: remembered gain, the FCC station list, logos and art.

### How 2b is done (planned 2026-12-03, after 2a)

**Found first:** Swift 6.4, Xcode 27.2 and CMake 4.5 are on the MacBook; CMake builds Swift only
with the Ninja or the Xcode generator, and `macos/build` used Makefiles. The tablet layout
(`layout-sw600dp-w720dp/activity_main.xml`): left pane = the radio (❮ VFD with its "HD" light ❯,
⏸ ⏹; the HD program buttons, ⏺, ⚙; presets, the album art, logo + station name + ☆, program
name, status hint, song title / artist, the start button, the signal line with its ● dot, the
"other station's HD" notice); right pane = the signal details table (MainActivity fills it in),
the debug text and the speed test.

- **2b-0, the build tool:** Homebrew's `ninja`; `macos/build` made again with `-G Ninja` (it is
  git-ignored output). Not the Xcode generator: the build stays the same two cmake commands.
  Proof: hidefradio builds, 0 warnings.
- **2b-1, the audio out of the command-line radio:** the pull thread, the ring and the AudioQueue
  move from hidefradio.cpp into `macos/audio/macaudio.{h,cpp}` with a small C API (start, stop,
  flush, gaps), used by hidefradio and the app - written once. Proof: 0 warnings, and hidefradio
  with the V4 - which is also the open test of the live gain watchdog on the Mac (2a-2).
- **2b-2, the app shell:** `macos/app/`, a SwiftUI app built as `HiDefRadio.app` by the same CMake
  (Info.plist with the version from version.properties; ad-hoc signed with `codesign -s -`;
  macOS 14 or later; Swift 6 language mode, 0 warnings). Swift imports engine.h and macaudio.h
  through a module map in `macos/app/` (core/ unchanged). The threads as on Android: the UI reads
  the signal once a second; ONE serial "engine" queue makes every control call (open, tune,
  program, stop), the 2 s alignment and the 1 s gain watchdog; the audio is macaudio's. Quitting
  stops the stream and closes the dongle. Proof: the window plays a station with the V4.
- **2b-3, the two-pane window, as on the tablet:** left = ❮ / VFD with "HD" / ❯, ⏸ ⏹, the HD
  program buttons, station and program name, song title and artist, the start button, the
  signal line with its ● dot; right = the signal details table with MainActivity's rows (its
  row-building ported from Kotlin), the Watchdog row included. Settings: the dongle
  (`hidef_list_dongles`) or an rtl_tcp host:port, gain auto / manual, HD Radio auto / digital /
  analog; the Americas defaults for the rest (as hidefradio).
- **Proof:** development runs with the V4 along the way are not numbered; the finished 2b is one
  Mac test, build 47: the app and hidefradio, FM stations, program switching, the blend, the
  Watchdog row, and Quit leaving the dongle free for the next run.
- **Left for later:** remembered gain, the FCC station list, logos and album art, presets,
  recording, the debug text and the speed test, an app icon.

## Version numbers (proposed 2026-11-24; decided 2026-12-02: its own step right after 0b)

Until that step, `versionCode` / `versionName` stay hand-edited in `app/build.gradle.kts`, but the
counter rule below already applies: a build takes the next free number when it goes onto a device.

Two numbers, as on Android today: the **version** people see (1.4.1) and the **build number**
(Android's `versionCode`, the Mac's `CFBundleVersion`).

- **One file holds both:** `version.properties` at the top of the repo (`VERSION=1.4.1`, `BUILD=42`).
  - Android's `build.gradle.kts` reads it instead of having the numbers written in.
  - The Mac build reads the same file into the app's Info.plist and `hidefradio --version`.
  - The engine gets `hidef_version()` in `engine.h`, so both apps can show which engine they run.
  - Done in its own small step right after 0b (so `hidef_version()` goes straight into the new
    `engine.h`), with a phone test (the app must show the same numbers as before).
- **One build-number counter for everything:** both apps, both branches, test builds and releases.
  - It goes up by one for every build that goes onto a device: a phone test, a Mac test, a release.
  - The numbers never repeat. "Build 47" then means one exact commit, whichever app or branch it was.
  - `tools/bump.sh` does the bump. It reads the number on `main` and on `macos-port`
    (`git show <branch>:version.properties`), writes the higher one + 1, and says which it took,
    so a release from `main` can't clash with a port build.
- **The version follows the engine:**
  - Same major.minor = same engine and features. The first Mac release takes the version of the
    Android release it ships with (say both are 1.5).
  - A fix in only one app bumps only the third number of that app (Mac 1.5.1 while Android stays 1.5).
  - The next engine change brings both to the same new version again.
- Debug builds keep the `-dev` ending (Android already does this), so test installs are easy to spot.

### How the version step is done (planned 2026-12-03)

- `version.properties` at the top of the repo: `VERSION=1.4.2`, `BUILD=44`, and the per-build
  history notes that were in the Gradle comment.
- `app/build.gradle.kts` reads it (java.util.Properties) instead of having the numbers written in.
- `hidef_version()` in engine.h: a constant text, e.g. "1.4.2 (build 44)" (not freed). The numbers
  reach the engine through a generated header, `hidef_version.h`: `core/CMakeLists.txt` makes it
  from version.properties (and re-runs when the file changes); the harness's `build.sh` makes its
  own next to its engine copy. So a later bump changes no compile flag (the harness's recorded
  flags stay put).
- `tools/bump.sh`: `git fetch`, then the build number on this checkout, `main`, `macos-port` and
  their `origin/` copies (version.properties, or Gradle's `versionCode = N` line where the file
  doesn't exist yet - not its comment, which also says "versionCode"); writes the highest + 1 and
  prints what it saw. `-n` = only say it. Never commits.
- This step doesn't raise the number (still 44): the proof is that everything shows the same
  numbers as before - the APK (aapt2: versionCode 44, 1.4.2-dev), the library ("1.4.2 (build
  44)"), Settings > About on the phone; the Android compile commands differ only by the
  generated header's folder for engine.cpp; regress.sh IDENTICAL; `bump.sh -n` says main 41,
  macos-port 44, next 45. Its first real use: step 1's Mac test build (45).

## Decisions (were open questions)

1. **Recordings:** not copied into the repo. `regress.sh` reads them from `RECORDINGS=...`
   (see step 0a for the folder and the five files).
2. **`derek20la/rtl-sdr-blog`:** yes, fork it (branch `hidef`) in step 0b. The `gh` command
   is shown before it runs.

# macOS port: status

## Where we stopped (2026-12-02)

- Done: 0a (harness on the Mac, baseline), 0 (the move into `core/`, phone test passed), the
  regress baseline for build 43, and all three "before 0b" pieces: the Dec 2 recordings in
  `regress.sh`, the blend counter fix, the Android build tools on the MacBook (below).
- Step 0b (the C API) is done: its five sub-steps (below) and its phone test, build 44, built
  and installed from the MacBook (2026-12-03, passed). (Build 42 went to the AM auto-gain and build 43 to the AM
  blend hold + AM gain BER try + the short-delay FM fix - both 1.4.2, committed on this branch from
  the Lenovo, 2026-11-28 / 12-01; see `claude/Build_42_AM_autogain.md` and `claude/Build_43_*.md`
  in the claude.ai project.)
- The version step is done too (below, 2026-12-03): `version.properties` + `tools/bump.sh`.
- Step 1, the Mac command-line radio, is done (below): build 45, tested with the V4 on the
  MacBook in downtown Los Angeles (2026-12-03, passed; AM HD can't be received there).
- **Now: step 2** (Derek, 2026-12-03: the gain watchdog into the core first, then SwiftUI;
  PLAN.md, "How step 2 is done"): 2a-1 and 2a-2 done (below) - the engine runs the watchdog;
  build 46, phone test passed (2026-12-03). 2b, the SwiftUI window: 2b-0 to 2b-3 done (below);
  build 47, its Mac test, passed (2026-12-03); build 48, the gain control without the slider,
  build 49, remembered gain, and build 50, "Tuning…" while a tune is under way, passed too -
  build 51 took "Tuning…" out of the Android app again (Derek: not needed there; the Mac keeps
  it). Next for the Mac app: the rest of PLAN.md's "later" list (the FCC station list, logos and
  art, presets, recording...).
  Still open from the field test: the 1.4.2 release (builds 42 + 43, by merging macos-port into
  main), KIOZ alignment, the AM aligner's slow start, `app/build.gradle.kts` CRLF. It brings the macOS libusb backend into
  `core/CMakeLists.txt`, and the first real test of `hidef_open_usb_index` / `hidef_list_dongles`
  with the V4.
- **Regress baseline for build 43 (done on the Mac, 2026-12-02).** Harness rebuilt at 890d994.
  `sh regress.sh check` against the old (build 41) baseline said NOT IDENTICAL, exactly where
  expected: all 17 apptest `.out` hashes (the new `dips N` column) and `xeka-auto.wav` (the AM
  hold). Every other WAV (kmzt, kklq, kost, z90, xeka-hd) and every stand-alone test output still
  matched. New engine sources hash `27a8e2276e10d3c3`; compiler and flags unchanged. That the
  `.out` files differ *only* by the dips column was checked on Linux (build 42 against 43), not
  again on the Mac. Note: `amgaintest` (new in build 43) is built but is not part of `regress.sh`.
- **Field test, build 43 (San Juan Capistrano, 12-01 / 12-02;
  `claude/Field_test_2026-12-02_build43_SJC.md` in the claude.ai project):** AM HD held 95-100 %
  after the first lock (950 and 740), BER 3-5 %, the BER try never fired; no behaviour changes
  needed. What it leaves:
  - A cosmetic counter fix in `blend.hpp` `decide()`: a quick dip that meets a second short gap
    while fading back up is counted as "to analog" (and gets the "dropout ahead" reason). Audio
    byte-identical in the harness, but the counter and reason text change, so `.out` logs can.
    See decide item 3.
  - To watch: one 950 tune took 58.9 s to sync (every other tune 1.2-2.9 s). If it happens again,
    start an IQ recording right after tuning, so the acquisition can be replayed.
  - The 10 field-test recordings are on the MacBook in `1260 AM/IQ/Dec 2/` (950 XEKA x6, 740 KBRT
    x2, 105.3 KIOZ x2, plus the 9 screenshots). Not in `regress.sh` yet; candidates:
    `950AM_XEKA_12-02_1410` (shows the counter quirk) and `740AM_KBRT_12-02_1415` (second AM
    station, near clipping). Adding them means a new baseline: decide together with item 3.
  - Still open from the field test: the 1.4.2 release (builds 42 + 43) by merging `macos-port`
    into `main`; KIOZ low-r alignment; the AM aligner's ~14-18 s start; `app/build.gradle.kts`
    CRLF line endings.
- To decide first:
  1. Install Android's command-line build tools on the MacBook (Homebrew: a JDK, the SDK
     and the NDK), so phone builds no longer need the Lenovo. The commands are shown before
     they run. Releases stay on the Lenovo.
     **Decided 2026-12-02: yes, before 0b** (0b rewrites the JNI glue and the Android CMake; the
     `#ifdef __ANDROID__` code only compiles with the NDK, so the Mac should build the APK to catch
     mistakes before a Lenovo trip). Plan (updated 2026-12-02: Android Studio is now installed on the MacBook, not yet started):
     - JDK: Android Studio's own (its bundled JetBrains Runtime), so no Homebrew JDK.
     - Gradle 9.7.1 comes from the repo's wrapper (`gradle/wrapper/gradle-wrapper.properties`),
       the Android Gradle plugin 9.5.2 from `gradle/libs.versions.toml`; both download themselves.
       Android Studio's Gradle setting stays on "Wrapper" (its default).
     - With Android Studio's SDK Manager: SDK platform 37, NDK 30.0.16248370, CMake 3.22.1 (the
       versions `app/build.gradle.kts` asks for).
     - The Lenovo's `debug.keystore` is on the MacBook (outside the repo). It goes into
       `~/.android/` only with Derek's explicit OK, and before the first debug build: if there is
       no key there, the first debug build makes a new one, and a Mac build signed with that
       wouldn't install over the Lenovo's.
     - Proof: a Mac `assembleDebug`. `adb` comes with the SDK, so the phone can also be tested
       from the MacBook. About 3-4 GB.
  2. The version-number proposal in `PLAN.md` ("Version numbers").
     **Decided 2026-12-02: accepted as written, done as its own small step right after 0b**
     (`hidef_version()` goes into the `engine.h` that 0b creates). Until then the numbers stay
     hand-edited in `app/build.gradle.kts`, but a build takes the next free number when it goes
     onto a device; numbers are no longer reserved per step.
  3. (added 2026-12-02) Where the field test's counter fix goes. 0b's proof is "regress output
     identical", so the fix can't be in the same change as the 0b refactor: it goes either just
     before 0b (its own commit + a new baseline, phone-tested together with 0b) or after 0b.
     **Decided 2026-12-02: before 0b**, after first adding the Dec 2 recordings to `regress.sh`.
- **Before 0b, in order** (all decided 2026-12-02):
  1. `regress.sh` gets `950AM_XEKA_12-02_1410` and `740AM_KBRT_12-02_1415` (Auto) and
     `amgaintest`. No engine change, so every existing line must stay identical; new baseline.
     **Done 2026-12-02:** `check` showed only 8 added lines (no old line changed).
     xeka1410-auto ends `toAnalog 3 dips 5` and kbrt-auto `toAnalog 0 dips 0` (as in the field
     test); amgaintest's HD figures, 22.3 dB (950) and 19.2 dB (740), match it too. The two runs
     play 50 s and 37 s (the files are 52.1 s and 38.6 s).
  2. The counter fix in `blend.hpp` `decide()`. Proof: every WAV identical (new recordings
     too); only AM Auto `.out` lines may change (counter and reason text). New baseline.
     **Done 2026-12-02:** only `xeka1410-auto.out` changed: 64 status lines, identical once the
     `toAnalog` counter and the reason text are blanked; it now ends `toAnalog 0 dips 5` (was 3,
     dips unchanged). Every WAV and every other log identical. The fix also sets
     `reversible_ = false` explicitly (it already was false from the dip's start; the old path
     set it true, which would have let the dip turn back halfway).
  3. The Android build tools on the MacBook (item 1; needs the Lenovo's `debug.keystore`).
     **Done 2026-12-02:** with Android Studio's SDK Manager: SDK platform 37, NDK 30.0.16248370,
     CMake 3.22.1, Build-Tools 36.0.0 (no `buildToolsVersion` is set, so the plugin's default)
     and `adb`. Java = Android Studio's own (25). The Lenovo's debug key is in `~/.android/`
     (copied with Derek's OK); `local.properties` (git-ignored) points at the SDK. Build on the
     Mac, from the repo folder:
     `JAVA_HOME="/Applications/Android Studio.app/Contents/jbr/Contents/Home" sh gradlew assembleDebug`
     At fade1c1: BUILD SUCCESSFUL in 2 min 32 s (first run, downloads included), 0 warnings,
     8.9 MB `app-debug.apk`, signed `CN=Android Debug`, certificate SHA-256 `eca2e9fc...ed89f9`.
     Not installed on the phone: installing over the Lenovo's debug build is checked at 0b's
     phone test.
  4. Then 0b, proven identical against step 2's baseline; its phone build carries the
     counter fix too (one phone test for both).

## Step 2: the gain watchdog in the core, then SwiftUI (in progress)

**2a-1, the GainKeeper port (done 2026-12-03):**
- `core/src/gainkeeper.hpp`: GainKeeper.kt (build 43) line by line in C++ - the same ~40
  constants, state and rules in the same order, its long explanation carried over. Kotlin's
  arithmetic copied where it matters: 32-bit Float sums, `average()` as a Double sum (compared as
  a Double where Kotlin does, `.toFloat()` where Kotlin does), `maxOf` / `maxOrNull` as Java's
  Math.max (NaN, -0). Nothing includes it yet: neither app changes.
- `tools/harness/gainkeeperdiff.{sh,py,kt,cpp}`: the comparison (README, "gainkeeperdiff"). A
  simulated tuner and station drive both watchdogs in lockstep; every answer and all the state
  the app reads must be the same, and the answer becomes the next second's gain. Built with
  Android Studio's kotlinc and java.

**Proof:**
1. 300 + 5,000 runs (6.37 million ticks): identical. Then, with most runs rounding their
   readings as the app's text does (so averages tie exactly at thresholds), 5,300 runs (6.31
   million ticks): identical. Every rule fired: rule 1 ~124,000 times, rule 2 ~68,000, MER tries
   ~25,000 (10,600 kept), AM BER tries ~4,000, rule 4's no-sync walk 418.
2. The test catches mistakes: a copy with the keep margin 0.49 dB instead of 0.5, and one summing
   averages in float instead of Double (caught only once readings were rounded - the reason for
   the rounding), each differed within the first runs.
3. Not run: regress.sh and the Android build - nothing includes gainkeeper.hpp yet (2a-2).

**2a-2, the engine runs the watchdog (done 2026-12-03; build 46, phone test passed):**
- `engine.h`: `hidef_watch_gain(nowMs, &out)`, once a second, a control call (it sets the gain).
  The answer, `hidef_gain_watch`: what it did (OFF / RESTARTED / STEADY / CHANGED), from -> to
  and why (rules / a MER try / the no-sync walk / the AM BER try), the readings it used (for the
  log line), what the app may remember (freqHz, gain, quality - the storage stays in each app),
  and the counters MainActivity's "Watchdog" row shows.
- `engine.cpp`: RadioService.watchGain() moved in, in its order: take the peak (always); the
  checks (a source, streaming, auto gain, gain >= 0 - else restart); a new tune -> a new keeper
  from the tuner's gain steps, restarted, reading from the next call (`g_tuneGen`, bumped by
  `hidef_start_stream`); tick; a new gain with `hidef_set_auto_gain()`; the 20 s "remember" rule
  (REMEMBER_GAIN_AFTER_MS moved in too). `hidef_restart_gain_watch()` (PLAN.md) wasn't needed:
  the engine sees every tune itself.
- The readings are exactly what Kotlin parsed from `hidef_get_signal()` (checked key by key; each
  is commented in `hidef_watch_gain`):
  - gain: Kotlin `Math.round(gainDb * 10)` of the text's `g_gainTenths / 10` as "%.1f" - the engine
    uses `g_gainTenths`; the round trip was run for every gain 0.0-100.0 dB: 0 differ.
  - merLower / merUpper / fmQuietDb / amSnrDb ("%.1f") and ber ("%.6f"): printed with the same
    snprintf and read back with `strtof` (= Kotlin's `toFloatOrNull`: the nearest float to the same
    short decimal). Not finite -> Signal.parse's default, as Kotlin can't parse "nan" / "inf".
    amSnrDb: -99 while the analog AM is off, as the text prints it.
  - locked, merCount, berCount: the same decoder-status snapshot (`g_statusMutex`) the text uses.
  - am, gainSwept, gainNoEffect, demodOn, audioSource == auto, gainQuality (the text's own "while
    the swept gain is set" rule): the same globals and rules. The peak never went through text.
- Android: jni.cpp `watchGainNative(nowMs): DoubleArray` (22 values in a fixed order; a double
  carries every int, float and ms time exactly), named by the new `GainWatch.kt`.
  RadioService.watchGain() posts the call to the engine thread once a second - not while
  retuning, one at a time (gainBusy), with the retuneSeq check; `gainWatched()` logs the same
  "Gain watchdog: ..." line, calls GainMemory.set, and keeps the answer (`gainWatch`) for
  MainActivity's Watchdog row. `GainKeeper.kt` moved to `tools/harness/` (git mv): the three
  harness scripts compile it there and still take the old builds' copies from git history.
- Mac: hidefradio calls it every second, before the status line, and prints a change
  ("gain watchdog: peak ... -> 33.8 dB (was 29.7) (trying)"). Nothing is remembered on the Mac yet.
- Small expected differences on Android: after a tune, the first reading comes one second after
  the call that first sees the stream (before: one second after the last tick during the retune,
  so it depended on where the one-second tick fell); a retune shorter than a second can no longer
  slip past the restart; GainMemory is written on the engine thread (it was already read there,
  in startStream).

**2a-2 proof (on the Mac, 2026-12-03):**
1. `sh regress.sh check`: IDENTICAL to the baseline. (The harness never calls the watchdog, so
   this shows nothing else moved.)
2. `sh gainkeeperdiff.sh 50`, the Kotlin keeper compiled from its new place: IDENTICAL, 50 runs,
   61,274 ticks.
3. The Mac build (`cmake --build macos/build`): 0 warnings. `assembleDebug`: BUILD SUCCESSFUL,
   0 warnings; the APK has `watchGainNative` (native) and `GainWatch` (dex), no `GainKeeper`.
4. Phone test, build 46 (built and installed from the MacBook with `adb install -r`, the first
   install from this Mac - the phone had to allow its USB debugging key; moto g stylus 5G 2024,
   V4, downtown Los Angeles, FM; 2026-12-03, passed). Derek: the Watchdog row updated and the
   blend stayed smooth. The log (12:11-12:15):
   - 7 gain changes, all MER tries on 104.3 MYFM, each logged twice in the same millisecond - the
     engine's "Gain watchdog: 1.4 -> 2.7 dB" and RadioService's line in the old format ("peak
     -7.6 dBFS, MER 8.5 / 11.2, BER 0.33 % -> 2.7 dB (trying)"): the engine sets the gain inside
     the call. Two tries went back after 4-5 s (worse MER); 1.4 -> 2.7 was kept, and a try on to
     3.7 went back to 2.7.
   - Remembering, end to end: 104.3 came back at 12:12:58 with the old "remembered 1.4 dB (15.4
     when chosen)"; after the kept try and 20 s at 2.7, at 12:14:51 with "remembered 2.7 dB ...
     0.0 when chosen" - 0 = "tested", written by GainMemory.set from the engine's answer.
   - Retunes (104.3 -> 95.5 KLOS -> 104.3, and more): no watchdog action right after a tune (the
     first call after one only restarts). No crash of the app.
5. hidefradio's live watchdog with the V4 on the Mac (done with 2b-1's run, below): on 104.3
   MYFM the same pattern as the phone's - a MER try 1.4 -> 2.7 dB kept, tries back to 1.4 that
   went back to 2.7 after ~5 s - printed by hidefradio and logged by the engine, change for change.

**2b, the SwiftUI window (in progress; PLAN.md, "How 2b is done"):**
- **2b-0, the build tool (done 2026-12-03):** Homebrew's `ninja` 1.13.2. `macos/build` deleted
  (git-ignored output, a Makefiles build) and made again with
  `cmake -S macos -B macos/build -G Ninja -DCMAKE_BUILD_TYPE=Release`; the full build: 699 steps,
  16 s, 0 warnings. (Configuring still prints FFTW's own CMake deprecation notice - third-party,
  as before, not a compiler warning.)
- **2b-1, the audio out of the command-line radio (done 2026-12-03):** `macos/audio/macaudio.{h,cpp}`
  - hidefradio.cpp's pull thread, ring and AudioQueue, moved as they were, behind a plain-C API
  (`hidef_mac_audio_open / close / start / stop / gaps`) Swift can import. One change: a Core
  Audio failure halfway through opening now disposes of the queue instead of leaving it. CMake:
  a `macaudio` library (-Wall -Wextra) that brings hidefcore with it; hidefradio links only
  macaudio (naming both made the linker warn "ignoring duplicate libraries"). Build: 0 warnings.
  Proof, with the V4 on the MacBook (downtown Los Angeles): `hidefradio -v 104.3` for 150 s, then
  "q": tuned at 1.4 dB (by HD quality), HD sync after 0.69 s, the blend on HD all along, MER ~11,
  **gaps 0** on every status line; the live gain watchdog as on the phone (2a-2, item 5); "q" ->
  "stopping ... bye", exit 0. Unnumbered (a development run; the numbered Mac test is build 47).
- **2b-2, the app shell (done 2026-12-03):** `macos/app/` - HiDefRadioApp.swift (one Window;
  quitting or closing the window waits until the dongle is closed), Radio.swift (RadioService's
  job: ONE serial engine queue for every control call, the 1 s readings + gain watchdog, the 2 s
  alignment, `seq` so a queued job for an old tune skips itself; the last station kept in
  UserDefaults), Signal.swift (Signal.kt's parsing + the program list), RadioView.swift (the
  first window: ❮ frequency "HD" ❯, Start / Stop, a station field, the HD buttons, station / song,
  the signal line). `app/CHidef/module.modulemap` = engine.h + macaudio.h as the Swift module
  CHidef; `app/Info.plist.in` (version and build from version.properties, read from core's own
  CMake variables). CMake: Swift in `project()`, macOS 14 minimum, Swift 6 language mode, ad-hoc
  `codesign -s -` after every build. Two fixes on the way: Swift 6 flagged a main-thread constant
  read off the main thread (now `nonisolated`); CMake's old Swift rule put Ninja's dependency file
  inside the bundle and codesign refused it - policy CMP0157 NEW (CMake 3.29+), which needed one
  fresh `macos/build`. Build: 0 warnings; `HiDefRadio.app` signed adhoc, 1.4.2 / 46. Derek, with
  the V4: it played, tuned, switched programs, and quit cleanly while playing.
- **2b-3, the tablet's two panes and the settings (done 2026-12-03; build 47, Mac test passed):**
  - Signal.swift: a full port of Signal.kt's parse() - every key with its default and trimming,
    its derived values (holding, hdResting, otherHd, ownAnalogBack, blendAlone), constants and
    percent() / seconds().
  - Details.swift (new): MainActivity's details table ported row for row and word for word
    (signalDetails, analogRow / analogAmRow / cpuLine, rdsRow, blendRow, alignRow, watchdogRow -
    from the engine's GainWatch; overload values red), its signal line with the coloured ●
    (updateSignal, analogLine / analogAmLine / hdInBrackets: the S-meter bars, ST, RDS, weak), and
    Rds.kt's RBDS / RDS program-type names. Not ported yet: the FCC station row (no station list
    on the Mac), the "other station's HD" notice.
  - Radio.swift: MainActivity's weakReason() and stereoHeard() (the VFD's ● dot), "sound after"
    (RadioService.soundMs: from the tune request to the first audio - macaudio got
    `hidef_mac_audio_started_ms()`, on the app's clock); the settings applied as on Android.
  - RadioView.swift: the tablet's two panes. Left: ❮ VFD (the digits over their ghosts, "● HD"
    lights, the unit) ❯, Start / Stop, the station field, the HD buttons and ⚙, station / program
    line / song (HD, or RDS on the analog), the ● signal line, the source report + audio gaps.
    Right: "Signal details", always open.
  - SettingsView.swift (new, ⌘,): the source (a dongle from hidef_list_dongles, or an rtl_tcp
    host:port - at the next Start), the gain (Automatic, or a manual slider - live when let go;
    back to Automatic = a new tune), "HD Radio" Auto / Digital only / Analog only (live).
  - Build: 0 warnings.
- **Build 47 (1.4.2), the Mac test of step 2b (2026-12-03, passed):** built from 729e0d1 +
  version.properties; `hidefradio --version` and the app's CFBundleVersion say 47, the app signed
  adhoc. Derek, with the V4 in downtown Los Angeles: every test as expected - the V4 listed in
  Settings; 104.3 played; the VFD's "HD" light and stereo dot, station / program line / song, the
  green signal line; every details row filling in and updating ("sound after" included); HD
  Radio -> Analog only -> Auto live; a manual gain live (the Watchdog row gone) and back to
  Automatic (a retune); program switching; quitting while playing. hidefradio, then (60 s on
  104.3, "q"): the V4 opened at once (first try failed "usb_claim_interface error -3": the app,
  reopened, was still playing - correct, it holds the dongle while on; after ⌘Q it was free),
  8.7 dB by HD quality, HD sync after 0.83 s and on every status line, a MER try 8.7 -> 12.5 dB
  that went back, gaps 0, "bye", exit 0.
  - **For the next Mac build (Derek, 2026-12-03):** he doesn't like the look of the manual-gain
    slider. Proposed instead: a pop-up menu of the dongle's real gain steps
    (`hidef_get_gain_steps`) with − / + for one step at a time. -> build 48.
- **Build 48, the gain control (done 2026-12-03; build 48, Mac test passed - Derek: "looks good,
  works"):** Settings' manual gain
  is a pop-up menu of the tuner's own steps plus − / + (a ControlGroup, each button greyed at its
  end), every pick one live gain change (hidef_set_gain). The steps: Radio.gainSteps, asked from
  the engine each time a dongle opens and remembered (UserDefaults "gainSteps"); before the first
  open, librtlsdr's R820T / R828D table (29 steps, 0.0-49.6 dB - the V4's tuner). The manual gain
  is now stored in tenths ("gainTenths", default 297 = 29.7 dB) and snapped to the dongle's
  nearest step; build 47's slider value ("gainDb") isn't carried over. Build: 0 warnings.
- **Build 49, remembered gain (done 2026-12-03; build 49, Mac test passed):** Derek, with the V4:
  works as described - the first tune "searched", 1 station remembered after ~30 s, the next tune
  "(auto, remembered)" with a shorter "sound after", Forget -> 0 and a search again. Seen in
  passing (not build 49's): right after Start, for a blink, the signal line said "Searching for
  HD…" and the details "off (Digital only)" before Auto. Cause: until the first reading the window
  shows `Signal.none`'s defaults with running = on (demodOn = false reads as Digital only) - the
  Android app does the same (MainActivity: running = the service exists, Signal.NONE while
  retuning); the Mac also waits up to 1 s after a tune for its first reading.
  -> fixed in build 50 (below). Build 49's code: `GainMemory.swift`, the
  Android app's GainMemory.kt line for line (UserDefaults dictionaries "gainMemory": frequency ->
  tenths, "gainQuality": frequency -> gain * 1000 + quality; get / quality / set - writing only
  what changed / count / clear). Radio: each tune on Automatic hands the engine the remembered
  gain and its quality note (hidef_start_stream's hint, as RadioService.startStream(); before:
  -1 / -1, the full search every time); when the watchdog's answer says "remember" it is stored
  (GainWatch now carries remember / freqHz / rememberTenths / rememberQuality). Settings:
  "Remembered gains" - the count and "Forget remembered gains…" (asks first). hidefradio still
  passes no hint (a test tool: the full search every tune). Build: 0 warnings.
- **Build 50, "Tuning…" while a tune is under way - BOTH apps (done 2026-12-03; build 50: Mac test
  passed; on the phone it worked as expected, but Derek doesn't want it on Android - "it fixed a
  problem that really didn't exist" there - so Android goes back in build 51, below):** the blink
  Derek saw on the Mac (build 49, above). Checked on Android first, as
  Derek never saw it there: the same moment is in its code (RadioService.signal() = Signal.NONE
  while `retuning` - the gain search + start, ~0.5 s; MainActivity refreshes every second and on
  taps with running = the service exists), but there it is all but invisible - the signal line's
  "Searching for HD… 0.0 s" is also what every real tune says before sync, and "off (Digital
  only)" is only in the details (closed by default on a phone; a small row for < 0.5 s on a
  tablet). The Mac showed it more: its details pane is always open, Start's "tune" includes
  opening the dongle and Core Audio, then up to 1 s to the next reading. The fix, the same in both:
  `Signal.isNone` (Kotlin: `this === NONE`; Swift: no values) -> the signal line "Tuning…" (grey ●,
  new string `signal_tuning`) and the details one row "Radio: tuning…". Mac also: the first reading
  right when a tune finishes (`readSignal()` in tunedDone), not at the next tick. Builds: Mac 0
  warnings; assembleDebug 0 warnings.
- **Build 51, Android back as it was (done 2026-12-03; build 51, phone test passed - "as before":
  a tune says "Searching for HD…" again, no "Tuning…"):** Derek, after build
  50's phone test: "it fixed a problem that really didn't exist" on Android. Signal.kt,
  MainActivity.kt and strings.xml restored exactly as before the fix (`git checkout 6dc113e~1 --`
  the three files: 16 lines out, nothing else had touched them). The Mac keeps "Tuning…" (its
  details pane is always open - there the blink was real); Signal.swift says it is the Mac's own.
  A new number because the phone has 50 (Android won't install a lower versionCode over it).

## Step 1: the Mac command-line radio (done, 2026-12-03; build 45 tested on the MacBook)

**1a, the macOS libusb backend (done 2026-12-03):**
- `core/CMakeLists.txt`: an `elseif (APPLE)` branch for libusb - the same core files plus
  `os/darwin_usb.c`, `events_posix.c` and `threads_posix.c`, libusb's own `Xcode/config.h`, and
  what libusb's configure.ac links on macOS (`-lobjc`, IOKit, CoreFoundation, Security). Neither
  Android nor macOS = a stop with a message. Before FFTW: `CMAKE_POLICY_VERSION_MINIMUM 3.5`,
  only on CMake 4 or newer (Homebrew's 4.5.1 refuses FFTW's `cmake_minimum_required(3.0)`).
- `macos/CMakeLists.txt` (new): the Mac build's top level - arm64, `-O2` in Debug (as
  Android's top level), `add_subdirectory(core)`. 1b adds the program. `/macos/build/` is in
  `.gitignore`.
- nrsc5's `strndup.c` is no problem on the Mac: it is inside `#ifndef HAVE_STRNDUP`, which our
  `nrsc5-config/config.h` defines.

**Proof:**
1. On the Mac (Apple clang 21, Homebrew CMake 4.5.1, Release): configure OK ("NEON ON",
   "version 1.4.2, build 44"); the six libraries (usb-1.0, rtlsdr, fftw3f, faad_hdc, nrsc5,
   hidefcore) build with 0 warnings, ours or third-party. The only notice: CMake's
   "deprecated" note on FFTW's `cmake_minimum_required` (it no longer stops the build).
2. Android: `configureCMakeDebug` re-ran (compile_commands.json newer than the edit), and the
   845 compile commands are identical to before 1a. assembleDebug OK, 0 warnings.

**1b, the command-line radio (done 2026-12-03):** `macos/cli/hidefradio.cpp`, built by
`macos/CMakeLists.txt` (with `-Wall -Wextra`).
- `--list`, `--version`, `-d -p -s -g --tcp -v`, a station as `95.5` (MHz) or `1260k` (kHz);
  while playing: `1`-`8` (program), `f <station>` (retune), `d` (details), `q` / Ctrl-C.
- Before every tune, RadioService.startStream()'s settings with the app's defaults (Settings.kt,
  the Americas region): auto source, unmatched HD plays the HD, stereo auto, 75 us, AM 5000 Hz,
  AM de-emphasis on, no FCC list / no saved logo ("" / false, "" / -1), gain auto with no hint.
- Threads as on Android: the main thread is the control thread (tune, commands, the 2 s
  `hidef_measure_alignment`, a status line a second); a pull thread runs AudioPlayer.kt's loop
  (0.25 s pre-buffer, 4,096 values / 200 ms) into a lock-free ring (~0.74 s), waiting while it
  is full; the AudioQueue callback only copies from the ring (silence + a gap count when short).
- Without `-v` the engine's log lines (stderr) go to /dev/null; our own messages keep the real
  stderr. SIGPIPE ignored; Ctrl-C only sets a flag, then the dongle is closed properly.

**Proof:**
1. Build (Apple clang 21, Release, `-Wall -Wextra` on our file): 0 warnings. The program
   (1.9 MB) needs only macOS's own libraries at run time (otool: AudioToolbox, CoreFoundation,
   IOKit, Security, objc, libSystem, libc++) - nothing from Homebrew.
2. `--version`: "hidefradio 1.4.2 (build 44)". Wrong inputs (`1260`, `-p 9`, `-s loud`): a clear
   message each, exit 2. `--list` without a dongle: "no RTL-SDR dongle found" (libusb's macOS
   backend walked the USB bus fine).
3. End to end over rtl_tcp (the harness's `rtltcp_replay.py --live`, KOST 103.5, 15.5 s), with
   commands on a timer: connected, auto-gain by HD quality (12.5 dB), HD sync on KOST (MER about
   9/10 dB, BER about 0.001), HD1 -> HD2 -> HD1, alignment 2,485 ms -> blend analog -> HD, `d`
   printed the details, `q` -> "stopping ... bye", exit 0. Played on the Mac's speakers with 0
   gaps for the whole recording; after it ended (the server: "sent 15.6 s, closing") the
   callback played silence (gaps counted) and the program stayed responsive.
4. Not tested yet (1c, with the V4): open by number, a live antenna, an analog-only station, AM,
   a retune with `f`, Ctrl-C and an immediate reopen.

**1c, the test with the V4 on the MacBook (done 2026-12-03, build 45; downtown Los Angeles):**
- `tools/bump.sh` (its first real use): highest seen 44 (main 41) -> BUILD=45; the rebuild
  picked it up by itself (`--version`: "1.4.2 (build 45)").
- Run from here with typed commands on a timer (Derek listened); every session exit 0, 0 gaps:
  1. `--list`: "0: RTLSDRBlog Blog V4 (serial 00000001)"; opened by number, tuner R828D.
  2. FM HD 103.5 (KOST): auto-gain by HD quality 8.7 dB; HD sync, MER 11-14 dB, BER ~0.00005;
     blend analog -> HD after ~13 s (alignment 2,485 ms); HD2 ("sub") and back to HD1; retune
     `f 102.7` (KIIS): auto-gain 3.7 dB, HD sync (lower sideband weaker, MER 1-7), blend -> HD
     after ~13 s; `q` clean. About 55 s.
  3. Analog FM, `-s analog 103.5`: "blend off, no HD" (nrsc5 not run), 15 s.
  4. AM 640k (KFI, analog - no AM HD receivable downtown): auto-gain 25.4 dB, carrier locked,
     SNR 24 dB, 1.5 Hz off; 20 s.
  5. Ctrl-C (SIGINT) after 10 s of KOST with no input at all (stdin ended): "stopping ... bye";
     started again at once: the V4 opened, KOST with HD sync - the first run had released it.
- Derek: all sounded clean (the HD, the analog -> HD crossfade, HD2, analog FM, AM).

## The version step (done, 2026-12-03; the numbers stay 1.4.2 / build 44)

**What changed:**
- `version.properties` at the top of the repo: `VERSION=1.4.2`, `BUILD=44`, what the numbers
  mean, and the per-build history notes (until now the comment on versionName).
- `app/build.gradle.kts` reads it through Gradle's `providers.fileContents` (so a change is
  never missed by the configuration cache); edited byte-exactly, its CRLF kept.
- `hidef_version()` in engine.h: "1.4.2 (build 44)", a constant. The numbers reach the engine
  through a generated `hidef_version.h`: `core/CMakeLists.txt` makes it (and re-runs when
  version.properties changes); the harness's `build.sh` and `objcheck.sh` make their own next to
  the engine copy - a header, not -D flags, so a bump changes no compile command.
- `tools/bump.sh [-n]`: `git fetch`, then the highest build number of this checkout, `main`,
  `macos-port` and their `origin/` copies (Gradle's real `versionCode = N` line where a branch
  has no version.properties yet), + 1, into version.properties. `-n` only says it.

**Proof:**
1. The APK (aapt2): versionCode 44, 1.4.2-dev - as before. Installed over build 44 on the phone
   (`adb install -r`); Derek: Settings > About still shows 1.4.2-dev (build 44).
2. The library contains "1.4.2 (build 44)" (`hidef_version()`).
3. Android compile commands: the same 845; only `engine.cpp` gained `-I .../core/generated`.
4. `regress.sh check`: IDENTICAL (the recorded flags included).
5. `bump.sh -n`: this checkout 44, main / origin/main 41, macos-port / origin/macos-port 44 ->
   next 45; nothing written.

## Step 0b: the C API (done, 2026-12-03; phone test passed, build 44)

**0b-1, the split (done 2026-12-02):**
- First `git mv core/src/native-lib.cpp core/src/engine.cpp` alone (19958c7), with every path
  that points at it; comments that describe history keep the old name. IDENTICAL.
- `core/include/hidef/engine.h`: the 44 functions + `hidef_free`, plain C, each commented from
  RadioEngine.kt's own comments. `engine.cpp` implements them: its 44 JNI entry points were
  converted by a script that checked every replacement's count; no JNI is left in it.
- `app/src/main/cpp/jni.cpp`: the 44 JNI functions under Kotlin's names, only type conversions.
  9b's `toJString` moved here unchanged and serves the same three calls (status, programs,
  signal); the rest use `NewStringUTF` as before. `readAudio` keeps its reused buffer and copies
  into the Kotlin array outside the engine's lock, as before.
- Android CMake: + `jni.cpp`, + `core/include`. Harness: `build.sh` copies `engine.h` and
  `jni.cpp` next to the engine (no new flag, so the "# build:" lines are unchanged);
  `apptest.cpp` includes `jni.cpp`, so its `J(...)` calls go through the Android wrappers.

**Proof:**
1. `regress.sh check`: IDENTICAL (the harness through `jni.cpp` -> `engine.h` -> `engine.cpp`).
2. Mac `assembleDebug`: successful, 0 warnings in the whole log. `libhidefradio.so` (arm64-v8a)
   exports the same 44 `Java_..._RadioEngine_` functions, plus the 45 `hidef_` ones. (The debug
   APK grew from 8.9 to 11 MB on disk only: Gradle updates debug APKs in place and left the old
   library's 2.3 MB as a gap; the entries add up to 9.2 MB, as before.)

**0b-2, the harness on `engine.h` (done 2026-12-02):**
- `apptest.cpp` calls the `hidef_*` functions directly, as the Mac app will: its 40 calls
  through the Kotlin names (39 `J(...)` + `getProgramNative` at the end of a long `printf`)
  became engine.h calls, and the fake JNIEnv (`FakeArray`, the function table, `str()`) went;
  a `text()` helper takes the engine's malloc'd text and frees it.
- The harness needs no JNI any more: `build.sh` no longer copies `jni.cpp` or the harness's own
  `jni.h`, and `tools/harness/jni.h` is deleted. `jni.cpp` is compiled by the Android build
  (the Mac `assembleDebug`), and stays in regress.sh's engine hash.
- Proof: with the old `build/stub/jni.h` and `build/jni.cpp` deleted first (so nothing could
  still use them), `regress.sh check`: IDENTICAL. (Also shows that no test station's text had
  characters the old fake `NewString` turned into "?".) No Android file changed, so no APK build.

**0b-3, the platform bits (done 2026-12-02):**
- `core/src/log.hpp`: Logcat on Android (the same `__android_log_print` calls), stderr elsewhere
  (message + newline, no tag: word for word what the harness's stand-in printed). Used by
  `engine.cpp`, `iqsource_tcp.hpp` and `iqsource_usb.hpp` under their old macro names.
- `sched_getcpu` only on Linux / Android (macOS: core -1 = "unknown"). `send()` uses
  `MSG_NOSIGNAL` where it exists; on macOS the rtl_tcp socket gets `SO_NOSIGPIPE` instead.
- `UsbSource::openIndex()` and `listDongles()`, with `hidef_open_usb_index()` and
  `hidef_list_dongles()` in engine.h - all behind `#ifndef __ANDROID__`. The after-open part of
  `open(fd)` moved word for word into a shared `opened()`, so both ways give the same report.
- The harness: `maccompat.h` deleted (no more `-include`), no stand-in `android/log.h`; the fake
  dongle (`rtl_stub.c`) got `rtlsdr_get_device_count` / `_usb_strings` (one dongle, number 0).

**Proof:**
1. `regress.sh check` (stale `build/maccompat.h` and `build/stub/android/log.h` deleted first):
   every checksum identical; the only difference was the recorded apptest flags (no
   `-include maccompat.h`). New baseline for that line.
2. Mac `assembleDebug`: successful, 0 warnings.
3. What Android compiles, compared after the preprocessor (the NDK's clang with Gradle's exact
   arm64 flags, `-E -P`, before and after): `jni.cpp` identical; `engine.cpp` differs by exactly
   5 added lines, the shell of the `opened()` split (`return opened(dev, report);`, `private:`,
   its header, `public:`) - the logging, `MSG_NOSIGNAL` and `sched_getcpu` expand as before, and
   nothing of open-by-index or `SO_NOSIGPIPE` reaches Android.

**Not tested yet:** `hidef_open_usb_index` / `hidef_list_dongles` only compiled and linked (against
the fake dongle) - their real test is step 1 with the V4. `SO_NOSIGPIPE`: no test drops an
rtl_tcp connection yet.

**0b-4, `core/CMakeLists.txt` (done 2026-12-02):**
- The NEON switch and the five libraries (libusb, librtlsdr, FFTW + NEON codelets, FAAD2,
  nrsc5) moved from the Android CMakeLists into `core/CMakeLists.txt` word for word, plus
  `hidefcore`: the engine (`engine.cpp`) as a static library, carrying `core/include` and the
  five libraries (and `log` on Android).
- The Android CMakeLists is now: `-O2` in Debug (kept at the top, so it covers `core/` and
  `jni.cpp` alike), `add_subdirectory(core)`, and the app's library = `jni.cpp` + `hidefcore`
  + `android` + `log`.
- The macOS libusb backend is not written yet: `core/` stops with a message on anything but
  Android. It comes with step 1, where it can be tested (PLAN.md, step 1).

**Proof:**
1. Gradle's `compile_commands.json` before and after (build folder normalised; the object
   files ignored): the same 845 compile commands for the same 693 files; 692 files with exactly
   the same flags in the same order (jni.cpp and every library file included). The one
   difference: `engine.cpp` no longer gets `-Dhidefradio_EXPORTS` (CMake adds it to the sources
   of a shared library; engine.cpp is in a static one now; nothing uses it).
2. Mac `assembleDebug`: successful, 0 warnings; `libhidefradio.so` still exports the 44
   `Java_..._RadioEngine_` functions and the 45 `hidef_` ones.
3. `regress.sh` not run: the harness builds with its own `build.sh` and reads no CMake file, so
   0b-4 can't change it.

**0b-5, the pins (done 2026-12-03):**
- `core/external/PINS.md`: one pin line per library (git: a commit hash; tar: a release URL and
  its SHA-256), what each is, our changes, and how the copies were checked. `tools/vendor.sh
  <lib>|all` reads the pin from there, fetches exactly that version, keeps this repo's way
  (LF line endings, nothing executable), applies our patch, replaces `core/external/<lib>`, and
  warns about files a `.gitignore` inside the library would hide.
- Each vendored copy was compared with its upstream (5 downloads, with Derek's OK): nrsc5 =
  `derek20la/nrsc5` 9dff25a; FFTW = the 3.3.10 release + one line in `neon.c`, now
  `core/external/patches/fftw.patch` (its CMakeLists' "3.3.9" is upstream's slip); libusb =
  the 1.0.30 release (only line endings differ: 23 Windows files); FAAD2 = tag 2.11.2 + nrsc5's
  HDC patch; rtl-sdr-blog = upstream `aed0ea1` (the closest of its 485 commits) + our
  `rtlsdr_open_fd()`.
- The rtl-sdr-blog fork (with Derek's OK): github.com/derek20la/rtl-sdr-blog, branch `hidef` =
  `aed0ea1` + one commit with our patch: `6927dce`.
- rtl-sdr-blog's two missing files are back: `cmake/Modules/Version.cmake` and
  `cmake/rtlsdrConfig.cmake` (added with `git add -f`; its own `.gitignore` says `*.cmake`).
- README and the app's NOTICES.txt (the licences screen) name the fork and the FFTW change.

**Proof:**
1. `vendor.sh all` re-vendored all five libraries from their pins: every SHA-256 and commit
   matched, both patches applied, and git saw no change in any existing file (content or mode).
   The only difference: the two restored cmake files.
2. Mac `assembleDebug`: successful, 0 warnings. (vendor.sh gives files their commit's or
   release's date, so the build only recompiled rtl-sdr-blog, whose fork commit is new; the
   contents were byte-identical anyway.)
3. `regress.sh check` (the harness's copies of FAAD2 and rtl-sdr-blog deleted first, so they
   came from the re-vendored files): IDENTICAL.

**Phone test, build 44 (MacBook, 2026-12-03): passed.**
- `versionCode` 44 (version 1.4.2, the debug build shows 1.4.2-dev), built on the MacBook:
  `assembleDebug`, 0 warnings. Engine-wise build 44 = build 43 + the blend counter fix; the rest
  of 0b only rearranged the code.
- Installed with `adb install -r` from the MacBook (moto g stylus 5G 2024) over the Lenovo's
  build 43 debug install, without uninstalling: so the MacBook signs with the same debug key, and
  the app kept its data.
- Derek's checks, all passed: the version; the dongle report (from the shared `opened()`); FM HD
  syncs and blends; a program switch; AM HD, with quick dips counted as dips and "to analog"
  staying at 0; the licences screen's new fork and FFTW lines.

## Step 0: the move into core/ (done, 2026-11-24; phone test passed)

**What changed:**
- `git mv`: `native-lib.cpp` and the 15 headers -> `core/src/`, `nrsc5-config/` -> `core/`,
  `external/` -> `core/`. 3932 renames, 0 lines changed inside them, so git keeps each file's history.
  `app/src/main/cpp/` now holds only `CMakeLists.txt`, and `build.gradle.kts` is unchanged.
- Only paths changed in: the Android `CMakeLists.txt` (`HIDEF_CORE` = `core/`); harness `build.sh`,
  `objcheck.sh`, `regress.sh`, a comment in `drifttest.cpp`; `lrcheck/run.sh` and a comment in
  `demod_app.cpp`; the READMEs, the links in `docs/how-the-blend-works.md`, and `NOTICES.txt`
  (the About screen's licence text now says "under core/external").

**Proof on the Mac:**
1. `sh regress.sh check` after a clean harness build: IDENTICAL. The engine sources hash
   `2e3b6428d9b76210` is the same as the baseline's.
2. The Android CMake, configured on this Mac (host compiler, no NDK) before and after the move:
   all 844 compile commands are the same files with the same flags. Only the object file names
   in the build folder differ: CMake names objects after the full path for sources outside its
   own folder. (This check needs `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` with Homebrew's CMake 4.5,
   because FFTW asks for CMake 3.0. Android's CMake 3.22 doesn't need it.)

**Found during the phone test:** our rtl-sdr-blog copy is missing two upstream files,
`cmake/Modules/Version.cmake` and `cmake/rtlsdrConfig.cmake`. Its own `.gitignore` (`*.cmake`) kept them out when it was first added, so they
were only ever on the Lenovo. The Android build doesn't use them: all six librtlsdr `.c` files compile
from the committed files with the Android flags. In 0b, `vendor.sh` brings them back, and the pin check
looks for the same problem in the other libraries.

**Not run:** `objcheck.sh` (needs a JDK, g++ and `sha256sum`) and `lrcheck/run.sh` (clones
ngsoftfm from GitHub). Their paths were updated but not tested.

**Phone test (Lenovo, 2026-11-24): passed.**
- Clean build (`app/.cxx` and `app/build` deleted): `gradlew clean assembleDebug` OK in 3 min,
  no compiler warnings. Its `compile_commands.json`: 844 entries (843 in `core\external`, plus
  `core\src\native-lib.cpp`), and none under `app\src\main\cpp`.
- Debug app (1.4.1-dev, build 41) installed on the moto g stylus 5G (2024) next to the normal install.
- FM HD syncs and blends analog -> HD; AM plays; the licences screen says "under core/external".
- The two leftovers on the Lenovo (`cmake/Modules/Version.cmake`, `cmake/rtlsdrConfig.cmake`) were
  deleted. rtl-sdr's own CMakeLists needs `Version.cmake`, so 0b must restore both.

**Build number:** from now on, every step tested on the phone gets the next build number
(since the version step: `BUILD` in `version.properties`, raised with `tools/bump.sh`), so test
installs can be told apart. 42 = the AM auto-gain,
43 = the AM blend hold / BER try, both 1.4.2. Since 2026-12-02 (PLAN "Version numbers") numbers are
taken in the order builds go onto a device, not reserved per step: 0b got 44 (2026-12-03).
A release from `main` in the meantime must skip past the branch's numbers.

## Step 0a: the harness on the Mac (done, 2026-11-24)

**What changed (only `tools/harness/`):**
- `jni.h`: the harness's own stand-in for the JDK's jni.h (the JNI types, the 12 functions).
  No JDK is needed any more, on macOS or Linux. The Android app still uses the NDK's jni.h.
- `maccompat.h`: on Apple only, `MSG_NOSIGNAL` = 0 and `sched_getcpu()` = -1 ("core unknown").
  Passed with `-include` to the apptest compile.
- `build.sh`: uses those two files instead of the JDK, and writes its flags to `build/flags.txt`.
  nrsc5 and FAAD2 compiled on the Mac with no changes.
- `regress.sh` and `regress-baseline.txt`: 16 recording runs, 7 stand-alone tests, one SHA-256
  per output, about 90 s. `sh regress.sh check` compares with the baseline.
- README: the build line (no JDK) and a `regress.sh` section.

**Proof:**
- The engine is `main` 6dbcf17's: `git diff 6dbcf17 -- app` is empty.
- Two runs back to back: all WAVs, the IQ recording and the 7 stand-alone tests were identical
  without any filter. The apptest logs differed only in real-clock fields, which are now blanked:
  "N ms after tuning", "auto-gain took N ms", the status line's load %, and the COST line's load %.
- With the baseline recorded, `sh regress.sh check` printed IDENTICAL.
- The XEKA alignment comes out at 960.9 ms (the plan says 961 ms).

**Not done / notes:**
- `objcheck.sh` still needs a JDK and `sha256sum`, so it doesn't run on the Mac yet. Its paths
  change in step 0 anyway.
- The baseline is for Apple clang 21.0.0 on arm64. Another compiler can give different numbers.

**What I needed from you:** nothing for 0a.

# HiDef Radio

![HiDef Radio: over-the-air FM and digital radio for RTL-SDR dongles](store/feature_graphic_1024x500.png)

A radio for the **RTL-SDR dongle**, on Android and the Mac. Listen to **HD Radio™ (NRSC-5)** on FM and AM and to ordinary **analog FM and AM**, with a smooth blend between digital and analog, like a car radio.

On Android, plug the dongle into the phone with a USB-OTG adapter: no root, no computer, no internet connection needed. A dongle on another computer over your Wi-Fi works too. Everything you hear and see comes from the antenna: audio, station names, song titles, station logos and album art.

> **Status: 1.5.1.** Android: on [Google Play](https://play.google.com/store/apps/details?id=io.github.derek20la.hidefradio), and as an APK on the [Releases](https://github.com/derek20la/HiDefRadio/releases) page. Mac: a beta, also on the [Releases](https://github.com/derek20la/HiDefRadio/releases) page.

<p>
  <img src="store/screenshots/1_hd_station_and_favorites.png" width="250" alt="An HD station with its logo, song title and the favorites strip">
  <img src="store/screenshots/3_analog_fm_with_rds.png" width="250" alt="Analog FM with the signal meter, stereo and RDS">
  <img src="store/screenshots/4_signal_details.png" width="250" alt="The signal details">
</p>

## HiDef Radio for Mac (beta)

<p>
  <img src="store/mac/1_now_playing.png" width="520" alt="HiDef Radio for Mac in dark mode: an HD station with album art, the favorites strip and the signal details">
  <img src="store/mac/2_light_compact.png" width="298" alt="HiDef Radio for Mac in light mode, the compact window without the signal details">
</p>

The same radio on the Mac: HD Radio and analog FM and AM from an RTL-SDR dongle, as a universal app (Apple silicon and Intel) for macOS 14 or later. **[Download the 1.5.1 beta 1](https://github.com/derek20la/HiDefRadio/releases/tag/v1.5.1-mac-beta1)**. The beta is not signed with an Apple Developer ID, so macOS stops it the first time you open it: follow "The first open: Open Anyway" on that release page.

## Features

### What it receives

- **HD Radio on FM and AM**: HD1 and the extra programs (HD2 up to HD8), with a button for each program the station carries. On AM the **enhanced layer (P3)** is decoded too, for fuller sound on the stations that send it. AM needs a dongle that tunes AM: the RTL-SDR Blog V4 or V4L.
- **Analog FM in stereo**, with a stereo-to-mono blend as the signal gets noisy, and **RDS / RBDS**: call letters, program type, RadioText, title and artist.
- **Analog AM** with a synchronous detector, and **C-QUAM AM stereo**.
- Band plans for the Americas, Europe and most of the world, Japan and Brazil.

### The blend

- In **Auto** the analog sound starts right away. About ten seconds later the app has lined up the analog and the HD audio in time and loudness, and crossfades to HD without a skip or a jump in volume.
- The HD audio is decoded about 2.5 seconds ahead, so the blend fades back to analog *before* a dropout and returns once the HD is clean.
- It corrects the clock error of cheap dongles, and copes with stations whose analog and HD are processed very differently.
- **Digital only** and **Analog only** are there too. On a station without HD, Auto rests the HD search to save battery.

[How the blend works](docs/how-the-blend-works.md) explains it step by step.

### For listening

- A "now playing" screen with a glowing VFD-style frequency display, station name, title and artist, album art and station logos.
- **Favorites** as a strip of logo tiles: drag to reorder, long-press to rename or delete, export and import as a text file.
- **Recording**: AAC audio, CU8 IQ samples, or both, into a folder you choose, with an optional gain log (a small .txt with every gain change and why).
- **Android:** plays in the background, with media controls in the notification, on the lock screen, and from headsets, Bluetooth and car radios. **Mac:** Now Playing in Control Center.
- Light, dark gray and true black themes. On a tablet or the Mac the signal details stay open beside the radio.

### For radio people

- **Signal details**: sync, MER per sideband, BER, bit rate, quieting, carrier level and offset, pilot and stereo, the RDS code, the analog/HD alignment, gain and overload.
- A **5-bar signal meter** for analog FM, based on quieting rather than carrier level.
- **Tuner gain**, automatic or manual. Auto picks the gain by the quality of the HD signal and remembers it for each station.
- A **speed test** and a **battery line**, to see what the decoders cost on your phone.
- A **built-in station list** from FCC data (the US, plus the Canadian and Mexican stations on file). Nothing is looked up online.
- A notice when the HD on a frequency belongs to **another station** than the analog you hear.

### The dongle somewhere else: rtl_tcp

On Android and the Mac, Settings → Source → **rtl_tcp server on the network**: the dongle sits on a PC or a Raspberry Pi running `rtl_tcp -a 0.0.0.0` (port 1234; for a V4 use the [RTL-SDR Blog drivers](https://github.com/rtlsdrblog/rtl-sdr-blog)), and the phone or Mac gets the samples over the network. No OTG cable, and the phone can charge while it plays. It needs a steady 24 Mbit/s, so use 5 GHz Wi-Fi or a server on a cable. rtl_tcp has no password, so keep it on your home network. A dongle plugged into the phone always comes first.

On Android 17 and later, allow **Nearby devices** when the app asks (or later in Apps > HiDef Radio > Permissions). Without it the server can't be reached.

On the Mac, macOS 15 and later ask once whether HiDef Radio may find devices on your **local network**: allow it for rtl_tcp.

If the app says "can't connect … (no answer)":
- the phone and the server must be on the same network (a guest Wi-Fi keeps devices apart);
- on Windows, the Wi-Fi must be a **Private** network and the firewall must let TCP port 1234 in;
- **a VPN on the phone** must be off, or allow LAN access.

### Private by design

No ads, no account, no tracking. The only network connection the app makes is to the rtl_tcp server you type in; with a USB dongle it opens none at all. Recordings go only into the folder you pick. See the [privacy policy](https://github.com/derek20la/hidefradio-privacy).

## What you need

- **An RTL-SDR dongle**, an antenna, and for a phone a USB-OTG adapter or cable. The RTL-SDR Blog V4 is the tested dongle; other R820T / R828D dongles should work on FM. **AM needs a V4 or V4L.** A dongle without a temperature-compensated crystal (TCXO) is fine: the app corrects its clock error.
- **Android:** a phone with USB host (OTG) support, 64-bit ARM, Android 8.0 or newer.
- **Mac:** macOS 14 or later, Apple silicon or Intel.
- **For HD Radio:** a station that broadcasts it. HD Radio is on the air in the United States, Canada and Mexico; elsewhere the app is an analog FM and AM radio with RDS.

Power: with the dongle on the phone, the phone draws about 530 mA with the screen off (roughly 12 % of the battery per hour), two thirds of it for the dongle. Over rtl_tcp it is about 190 mA.

## Get the app

**Android**, two ways. Pick one and stay with it: the Play version and the APK are signed with different keys, so Android treats them as two different apps. To switch, export your favorites (Settings → Storage), uninstall, install the other and import them.

- **[Google Play](https://play.google.com/store/apps/details?id=io.github.derek20la.hidefradio)**: installs and updates like any other app.
- **The APK**: get the newest `HiDefRadio-...apk` from the [Releases](https://github.com/derek20la/HiDefRadio/releases) page and open it on the phone. It is built from this source with nothing added. The signing certificate's SHA-256 is `0f7ba7ed4584a04293a2a76fd8b2cfd4ff83416f1c66f0647d30c329d5032117`.

**Mac**: see [HiDef Radio for Mac (beta)](#hidef-radio-for-mac-beta) above.

### Feedback

Tell me which phone or Mac and which dongle you use, and what works or doesn't: open an issue here, or write to hidefradioapp@yahoo.com.

## Building

All native libraries are built from source; their sources are in `core/external`, so nothing needs to be downloaded separately.

### Android

1. Install **Android Studio** with NDK **30.0.16248370**, CMake **3.22.1** and Android SDK platform **37**.
2. Clone this repository and open the folder in Android Studio.
3. **Build → Assemble Project**, then run it on your phone. Wireless debugging works well, since the phone's USB port is taken by the dongle.

- The debug build installs as a separate app, **HiDef Radio dev**, so it can sit next to a release install.
- A release build is signed only if a `keystore.properties` file with your own key is in the project's root folder (the four lines are described at the top of `app/build.gradle.kts`). Without it the release build is just not signed.
- The native code is built for 64-bit ARM only, as plain arm64-v8a with NEON.

### Mac

Needs Xcode and Homebrew's `cmake` and `ninja`:

```
cmake -S macos -B macos/build -G Ninja
cmake --build macos/build
```

The app is `macos/build/HiDefRadio.app`. `sh macos/package.sh` makes the universal app (Apple silicon + Intel) and the DMG. It also needs `python3`: on its first run it downloads three small, hash-pinned packages from PyPI that lay out the DMG window (`macos/packaging/requirements.txt`).

## How it works

```
RTL-SDR dongle --USB--> libusb + librtlsdr     (or rtl_tcp over the network)
                           |  raw IQ samples, 1,488,375 samples/s
              +------------+-------------+
              |                          |
              v                          v
      nrsc5 (pipe mode)            fmdemod.hpp (FM) / amdemod.hpp (AM)
      HD audio, station name,      analog audio, signal meter,
      song info, logos, art        rds.hpp: RDS / RBDS
              |                          |
              |                    drift.hpp: the analog on the station's clock
              |                          |
              |   aligner.hpp: time offset and loudness between the two
              +------------+-------------+
                           v
                       blend.hpp   delay line, look-ahead, crossfade
                           |
              +------------+-------------+
              v                          v
   Android: JNI --> Kotlin        Mac: C API --> SwiftUI app
   AudioPlayer --> AudioTrack     macaudio.cpp --> AudioQueue
```

One stream of samples feeds both decoders. The HD audio follows the station's clock while the analog follows the dongle's crystal, so `drift.hpp` puts them back on one clock before the two are compared. [docs/how-the-blend-works.md](docs/how-the-blend-works.md) walks through the blend step by step, with pictures of the time line and pointers into the code. [docs/am-hd-improvements.md](docs/am-hd-improvements.md) describes the AM HD work in our nrsc5 fork: soft decisions, P3 enhanced audio, and the steps after them.

### Where things are

- `core/` is the shared C++ engine behind a plain-C API, `core/include/hidef/engine.h`. `core/src/engine.cpp` runs the sample source, nrsc5, the analog demodulator and the audio buffers.
- In `core/src`, self-contained C++17 headers with no platform code, free to lift for your own nrsc5 project:
  - `fmdemod.hpp` / `amdemod.hpp`: the analog FM and AM demodulators (stereo, C-QUAM, signal meters); `vec4.hpp` is their NEON / plain C++ layer.
  - `rds.hpp`: the RDS / RBDS decoder.
  - `drift.hpp`: the clock correction.
  - `aligner.hpp`: the analog-vs-HD time offset and loudness.
  - `blend.hpp`: the delay line, the look-ahead and the crossfade.
  - `hdsearch.hpp`: rests the HD search on a station without HD.
  - `stationid.hpp`: one station or two on a frequency?
  - `iqsource_usb.hpp` / `iqsource_tcp.hpp`: the dongle on USB or over rtl_tcp; `iqrecord.hpp`: IQ recording.
- `app/` is the Android app: `app/src/main/cpp/jni.cpp` joins the engine to Kotlin in `app/src/main/java/io/github/derek20la/hidefradio/` (`RadioService`, `MainActivity`, `Recorder`, `Presets` and the rest).
- `macos/` is the Mac app: SwiftUI in `macos/app`, audio in `macos/audio`, the DMG by `macos/package.sh`.
- `app/src/main/assets/stations/` is the station list, built from FCC data by `tools/fcc/make_stations.py`.
- `tools/harness` runs the whole engine on a computer against an IQ recording (`.cu8`), with no phone and no dongle; `tools/lrcheck` proves left and right in FM stereo.
- `store/` holds the screenshots and the Play listing pictures.

## Known limits

- After every tune you hear about ten seconds of analog before the HD takes over: measuring the alignment takes that long.
- In Auto, HD1 plays about 2.5 seconds behind Digital only on FM, and the sound on AM starts about 3 seconds after tuning. That delay is what makes the look-ahead possible.
- AM needs an RTL-SDR Blog V4 or V4L. AM HD and analog AM are well tested on the air. C-QUAM AM stereo is there for the few stations that still send it.
- Android: 64-bit ARM phones only. The Mac app runs on Apple silicon and Intel.
- The Mac app is a beta, not signed with an Apple Developer ID: macOS asks once before the first open.
- Most testing so far has been in the LA area. Reports from other places, phones and dongles are welcome.

## Plans

A DX log, seek and scan, and a time-shift pause. What each release brought is on the [Releases](https://github.com/derek20la/HiDefRadio/releases) page.

## Credits and licenses

HiDef Radio stands on the shoulders of these projects:

| Component | What it does | License |
|---|---|---|
| [nrsc5](https://github.com/theori-io/nrsc5) v3.2.0 + HiDef Radio patches ([derek20la/nrsc5](https://github.com/derek20la/nrsc5/tree/hidef) @ [`9dff25a`](https://github.com/derek20la/nrsc5/commit/9dff25a0910a95d0572b7a6e8feeb76ba85353bd)) | HD Radio decoder | GPL-3.0-or-later |
| [librtlsdr, RTL-SDR Blog fork](https://github.com/rtlsdrblog/rtl-sdr-blog) + `rtlsdr_open_fd()` + a macOS fix ([derek20la/rtl-sdr-blog](https://github.com/derek20la/rtl-sdr-blog/tree/hidef) @ [`9db8f21`](https://github.com/derek20la/rtl-sdr-blog/commit/9db8f215efa41666fdae0bcd7d14523d7d2efbac)) | Dongle driver (V4 support) | GPL-2.0-or-later |
| [libusb](https://libusb.info) 1.0.30 | USB access | LGPL-2.1-or-later |
| [FFTW](https://www.fftw.org) 3.3.10 | Fast Fourier transforms | GPL-2.0-or-later |
| [FAAD2](https://github.com/knik0/faad2) 2.11.2 + nrsc5's HDC patch | AAC audio decoder | GPL-2.0-or-later |
| [DSEG](https://www.keshikan.net/fonts-e.html) font (DSEG7 Classic) | VFD frequency display | SIL OFL 1.1 |
| Material icons (settings, play, pause, skip, stop) | ⚙ and media buttons | Apache-2.0 |
| AndroidX, Material Components, Kotlin | Android libraries | Apache-2.0 |

- **Code from FAAD2 is copyright (c) Nero AG, www.nero.com.**
- **Changes to bundled code** (every fix, and the exact version of each library, is in [`core/external/PINS.md`](core/external/PINS.md)):
  - nrsc5: our fork [derek20la/nrsc5](https://github.com/derek20la/nrsc5/tree/hidef) = v3.2.0 + our changes: a faster HD search, the standard left / right and polarity in HD audio, MER named by its true sideband, AM HD that keeps its sync through a short fade, and for 1.5.1 soft-decision AM HD decoding with the enhanced layer (P3).
  - librtlsdr: our fork [derek20la/rtl-sdr-blog](https://github.com/derek20la/rtl-sdr-blog/tree/hidef) adds `rtlsdr_open_fd()`, so Android's USB permission can open the dongle, and a macOS fix for stopping the stream safely.
  - FAAD2: nrsc5's HDC patch. FFTW: one line, so NEON is always used on 64-bit ARM.
- **Station list** (`app/src/main/assets/stations/`): made from the FCC's FM Query and AM Query (US government data, public domain) by `tools/fcc/make_stations.py`. To refresh it, follow the steps at the top of that script.
- **Thanks** to [redsea](https://github.com/windytan/redsea) (MIT), used to cross-check the RDS call-letter and character tables. No code was taken.
- **Thanks** to [ngsoftfm](https://github.com/f4exb/ngsoftfm) (GPL, the SoftFM family) and [Gqrx](https://github.com/gqrx-sdr/gqrx), the reference FM stereo decoders in the left/right check. Test tools only - nothing of them is in the app.
- **Ideas borrowed** (with thanks) from [nrsc5-dui](https://github.com/markjfine/nrsc5-dui) and the [SDRSharp NRSC5 plugin](https://github.com/tuxcator/SDRSharp-NRSC5-Plugin), both GPL-3.0:
  - the logo cache
  - telling logos from album art
  - signal details
  - the sync-loss grace period
  - fades on program switch

Each library's own license file is in its folder under `core/external`. Inside the app, **Settings → About → Open-source licenses** shows the credits and the full license texts.

## Trademarks

"HD Radio" is a trademark of iBiquity Digital Corporation, an Xperi company. HiDef Radio is an independent hobby project. It is not affiliated with or endorsed by Xperi or iBiquity.

The station logos and album art in the screenshots were received over the air and belong to their owners.

## License

Copyright (C) 2026 Derek ([github.com/derek20la](https://github.com/derek20la))

This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the [LICENSE](LICENSE) file for details.

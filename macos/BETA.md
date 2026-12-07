<!--
BETA.md - the text of the Mac beta's GitHub pre-release (macOS port, the first beta's package -
build 79; PLAN.md "How build 79 is done", step 5). Pasted as the release's description; this
comment is not shown on GitHub.
Release title: "HiDef Radio for Mac 1.4.2 beta 1". The file attached: HiDefRadio-1.4.2-beta1-mac.dmg
(made by `sh macos/package.sh`). At release time fill in the SHA-256 below (`shasum -a 256` of the
DMG that is uploaded) and check the build number. The tag is decided when the release is planned.
Facts it rests on: no Developer ID (ad-hoc signed - Derek's decision), universal (Apple silicon +
Intel), macOS 14 or later (LSMinimumSystemVersion), Getting Started in AboutView.swift, the README's
rtl_tcp notes; AM (analog and HD) needs an RTL-SDR Blog V4 or V4L (Derek).
Left out on purpose (Derek, 2026-12-07): the FCC station list's age, that the Intel half was tried
only under Rosetta, the privacy details beyond one line - testers don't need them.
-->
# HiDef Radio for Mac - 1.4.2 beta 1

The first test version of HiDef Radio on the Mac: **HD Radio™ (NRSC-5)** and analog FM / AM from an
**RTL-SDR dongle**, with the blend between them, station names, song titles, station logos and
album art - the same radio as the Android app 1.4.2, made for the Mac.

It is a **beta**: please tell me what works and what doesn't (see [Feedback](#feedback)).

## What you need

- A Mac with **macOS 14 Sonoma or later** - Apple silicon (M1 and later) or Intel. One app runs
  natively on both.
- An **RTL-SDR dongle** and an antenna. No driver to install. **AM** - analog or HD - needs an
  RTL-SDR Blog **V4** or **V4L**.
- Or a dongle on another computer on your network, running `rtl_tcp` (Settings > Source).

## Install

1. Download **HiDefRadio-1.4.2-beta1-mac.dmg** below and open it.
2. Drag **HiDef Radio** onto **Applications**, then eject the disk image.
3. Open HiDef Radio from Applications.

### The first open: "Open Anyway"

This beta is not signed with an Apple Developer ID, so macOS stops it the first time. You allow it
once, and after that it opens like any other app.

**macOS 15 Sequoia and later:**
1. Open HiDef Radio. macOS says *"HiDef Radio" Not Opened - Apple could not verify "HiDef Radio" is
   free of malware...* - click **Done**.
2. Open **System Settings > Privacy & Security**, scroll down to **Security**: *"HiDef Radio" was
   blocked to protect your Mac.* Click **Open Anyway** (right after step 1 - the button stays for
   about an hour).
3. Confirm with your password or Touch ID, then click **Open Anyway** once more.

**macOS 14 Sonoma:** Control-click (or right-click) HiDef Radio in Applications, choose **Open**,
then **Open** in the message. (The System Settings way above works too.)

## Getting started

Plug in the dongle and connect the antenna, then click the frequency display (or just start typing)
and enter a station, e.g. 101.1 or 550. On a station with HD Radio the sound blends from analog to
HD by itself, after about ten seconds on FM and twenty on AM. **Help > Getting Started** has the
rest: stepping through the band, favorites, the signal details.

**rtl_tcp** (a dongle on another computer): Settings > Source. On the server, `rtl_tcp -a 0.0.0.0`
(port 1234; for a V4 the build from the [RTL-SDR Blog drivers](https://github.com/rtlsdrblog/rtl-sdr-blog)).
It needs a steady 24 Mbit/s - 5 GHz Wi-Fi or a cable. macOS 15 and later ask once whether HiDef
Radio may find devices on your **local network**: allow it for rtl_tcp (with a USB dongle the app
opens no network connection, and you can say no).

## Good to know

- Nothing is collected ([privacy policy](https://github.com/derek20la/hidefradio-privacy)).
- **Updating** to a later beta: drag the new one onto Applications and replace the old one; your
  favorites and settings stay.

## Feedback

Please open an issue on [GitHub](https://github.com/derek20la/HiDefRadio/issues) with your Mac
(model, Apple silicon or Intel, macOS version), your dongle, what you did and what happened.
**Radio > Debug Info** shows figures that help.

---
SHA-256 of HiDefRadio-1.4.2-beta1-mac.dmg: `(filled in at release)` - build 79.

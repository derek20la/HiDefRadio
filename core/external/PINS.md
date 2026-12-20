# The pinned libraries (core/external)

Every library the engine is built from is vendored here (a copy in the repo), and each one is
pinned in ONE place: its line below (macOS port, step 0b-5). `tools/vendor.sh <lib>` reads that
line, fetches exactly that version, applies our patch if the line names one, and puts the result
into `core/external/<lib>`. `git diff core/external/<lib>` then shows exactly what changed.

**To update a library:** change its line (a new commit hash, or a new release URL and its
SHA-256), run `tools/vendor.sh <lib>`, read the diff, build the app, run
`tools/harness/regress.sh check`, and update the version in `README.md` and
`app/src/main/assets/licenses/NOTICES.txt`. `tools/vendor.sh all` does every library, in the
order below (nrsc5 before faad2, whose patch comes from nrsc5).

- **git** pins name a commit by its full hash, which can never change. vendor.sh fetches that
  one commit and takes its files as `git archive` gives them (what GitHub's download archives
  hold).
- **tar** pins name a release archive and its SHA-256; vendor.sh refuses an archive that
  doesn't match.
- vendor.sh keeps the files the way this repo always has: plain LF line endings (libusb's
  Visual Studio files come with Windows CRLF), and no file executable (git kept every vendored
  file as 644; nothing here is run).
- It warns about files a `.gitignore` inside a library would hide from git: rtl-sdr-blog's
  `cmake/*.cmake` files were never committed until 0b-5 because its own `.gitignore` says
  `*.cmake`. Such files must be added with `git add -f`.

<!-- pins: start -->
```
# lib         kind  source                                                                             commit / SHA-256                                                  our patch
nrsc5         git   https://github.com/derek20la/nrsc5.git                                             bbf54caab129333aa456ae8f00bb5dcf32225dce
rtl-sdr-blog  git   https://github.com/derek20la/rtl-sdr-blog.git                                      9db8f215efa41666fdae0bcd7d14523d7d2efbac
faad2         git   https://github.com/knik0/faad2.git                                                 673a22a3c7c33e96e2ff7aae7c4d2bc190dfbf92                          patch=nrsc5/support/faad2-hdc-support.patch
fftw          tar   https://www.fftw.org/fftw-3.3.10.tar.gz                                            56c932549852cddcfafdab3820b0200c7742675be92179e59e6215b340e26467  patch=patches/fftw.patch
libusb        tar   https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2   fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf
```
<!-- pins: end -->

## What each pin is, and what we changed

| Library | Upstream | Our changes |
|---|---|---|
| nrsc5 | [theori-io/nrsc5](https://github.com/theori-io/nrsc5) v3.2.0 | Our fork [derek20la/nrsc5](https://github.com/derek20la/nrsc5/tree/hidef), branch `hidef`: one commit per fix (listed below). No patch file: the fixes are the fork's commits. |
| rtl-sdr-blog | [rtlsdrblog/rtl-sdr-blog](https://github.com/rtlsdrblog/rtl-sdr-blog) `aed0ea1` (2026-03-22, "fix declaration warning") | Our fork [derek20la/rtl-sdr-blog](https://github.com/derek20la/rtl-sdr-blog/tree/hidef), branch `hidef` = upstream `aed0ea1` + two commits: `rtlsdr_open_fd()` (opens the dongle from the USB file descriptor Android hands the app), and `9db8f21` (build 54, macOS only - `#ifdef __APPLE__`: `rtlsdr_read_async` waits until every USB transfer is back before freeing them; on macOS a cancel finishes later, and freeing them early crashed the next USB message - macos/STATUS.md, build 53). Not taken yet: upstream `67d4a4e` (2026-12-03, pyrtlsdr compatibility). |
| faad2 | [knik0/faad2](https://github.com/knik0/faad2) tag `2.11.2` | nrsc5's `support/faad2-hdc-support.patch` (HD Radio's HDC flavour of AAC), taken from the pinned nrsc5. |
| fftw | [FFTW](https://www.fftw.org) 3.3.10 release (its CMakeLists.txt says 3.3.9 - upstream's own slip; the files are 3.3.10's) | `patches/fftw.patch`: build 14, one line in `simd-support/neon.c` - no 32-bit NEON probe on arm64. |
| libusb | [libusb](https://libusb.info) 1.0.30 release | None. |

### Our nrsc5 fixes

Branch `hidef` of [derek20la/nrsc5](https://github.com/derek20la/nrsc5/tree/hidef) = v3.2.0 + one commit per fix, vendored at commit [`bbf54ca`](https://github.com/derek20la/nrsc5/commit/bbf54caab129333aa456ae8f00bb5dcf32225dce). Five changes so far: (1) a faster HD search (`src/sync.c`: the frequency-offset search uses a sine table and a polynomial arc tangent instead of about 1.7 million C-library calls a second; same sync decisions, about 40 % less processor time while searching); (2) HD audio with the standard left / right and polarity (`src/output.c`: stock nrsc5 v3.2.0 hands out its HD audio with left and right swapped and the polarity inverted, compared with the same station's analog audio decoded per the FM stereo standard - measured on 20 LA stations, see `tools/lrcheck/README.md`; the fork corrects it once, for every program, so the desktop nrsc5 built from it gets it right too); (3) the HD signal quality (MER) named by its true sideband (`src/sync.c`: in FM, stock nrsc5 mirrors the spectrum before decoding and called the sideband above the carrier "lower"; the fork reports lower = below the carrier, upper = above); (4) AM HD keeps its sync through a short fade (`src/frame.c`: stock nrsc5 drops the sync as soon as one AM P1 frame - 0.19 s - has an unreadable header, and coming back costs about 9 s; the fork gives up only after 3 s of such frames in a row - measured on KMZT 1260 and XEKA 950 recordings, an 8 s HD dropout became under 2 s; FM unchanged); (5) AM HD for HiDef Radio 1.5.1 (`bbf54ca`, one commit): soft-decision decoding (soft LLRs with per-carrier channel state) for P1, P3 and the PIDS, cancellers for the analog AM leaking into the nearest HD carriers, one channel estimate per frame, and the enhanced layer (P3) paired with the core and decoded by faad2 (`support/faad2-hdc-support.patch`; off by default, `nrsc5_set_enhanced_audio`). FM unchanged. The changes are marked "HiDef Radio patch" in the source.

## How the copies were checked (2026-12-02)

When the pins were set, each vendored copy (all of them unchanged since build 5, except FFTW's
`neon.c` in build 14 and nrsc5 since build 27) was compared with its upstream, file by file:

- nrsc5: identical to `derek20la/nrsc5` at `bbf54ca`.
- fftw: identical to the 3.3.10 release + `patches/fftw.patch`.
- libusb: identical to the 1.0.30 release, apart from the line endings of its 23 Windows files.
- faad2: identical to tag 2.11.2 + nrsc5's HDC patch.
- rtl-sdr-blog: upstream `aed0ea1` (the closest of its 485 commits) + our `rtlsdr_open_fd()`
  patch; missing were `cmake/Modules/Version.cmake` and `cmake/rtlsdrConfig.cmake` (hidden by its
  `.gitignore`), which vendor.sh brought back.

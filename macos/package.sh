#!/bin/sh
# package.sh - makes the Mac app that goes to testers: one universal HiDefRadio.app (Apple silicon
# + Intel) from two builds (macOS port, the first beta's package - build 79; PLAN.md "How build 79
# is done").
#
#   sh macos/package.sh
#
# What it does, in order:
#   1. Builds the Apple silicon half in macos/build (the everyday build, as every test build) and
#      the Intel half in macos/build/x86_64 (CMAKE_OSX_ARCHITECTURES=x86_64 - core/CMakeLists.txt
#      then leaves NEON out and builds FFTW's SSE2 codelets instead). Both from scratch
#      (--clean-first): a package must never hold an object file left over from an older build,
#      and only a full build shows every warning. Either half's warning stops the script - the
#      rule is 0 warnings.
#   2. Copies the Apple silicon HiDefRadio.app to macos/build/package/ and puts the joined program
#      in it: `lipo -create` makes one Mach-O file holding both the arm64 and the x86_64 program
#      ("universal"), and macOS runs the half that fits the Mac. The program
#      (Contents/MacOS/HiDefRadio) is the only code in the bundle (checked for build 79 with
#      `file`: the rest is the icon, the asset catalog, the font, the station list, the
#      licences), so it is the only file to join. The two halves' other files are compared first:
#      they must be the same, or the two builds were not made from the same sources.
#   3. Signs the joined app again, ad-hoc (`codesign --force --sign -`, as macos/CMakeLists.txt
#      signs every build): joining changes the program, so the arm64 build's signature no longer
#      fits it and macOS would refuse to open the app. Ad-hoc = no Developer ID (Derek's decision
#      for the beta): testers open it once with System Settings > Privacy & Security > Open
#      Anyway. The app has no entitlements, so none are given.
#   4. Checks the result: both architectures in the program, the signature valid (--strict), and
#      prints the version and build from its Info.plist.
#   5. Draws the DMG window's background (macos/packaging/make_background.swift, 1x + 2x) and joins
#      the two into one HiDPI TIFF (`tiffutil -cathidpicheck`: Finder picks the size for the
#      screen).
#   6. Makes the DMG with dmgbuild (Derek's choice, 2026-12-07 - it writes the window's layout
#      itself, no Finder scripting, no macOS question). dmgbuild runs from its own venv,
#      macos/build/dmgbuild-venv, made here on the first run: `python3 -m venv`, then exactly the
#      three wheels pinned with their hashes in macos/packaging/requirements.txt. The window:
#      macos/packaging/dmg_settings.py. The result:
#      macos/build/package/HiDefRadio-<version>-beta<N>-mac.dmg, volume "HiDef Radio <version>
#      beta <N>".
#
# The app's name in the package is "HiDef Radio.app" (Derek, 2026-12-07): Finder shows an app by
# its file name, and the build's HiDefRadio.app would read "HiDefRadio" under the icon - in the DMG
# and in Applications - beside "HiDef Radio" in the menu bar and on the background. Only the
# folder's name differs: the signature, the bundle ID (io.github.derek20la.hidefradio.mac) and so
# the settings are the same. The everyday builds keep HiDefRadio.app.
#
# Everything it makes is under macos/build/ (ignored by git). It commits nothing.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
BUILD=$REPO/macos/build                # the Apple silicon half (the everyday build)
BUILD_X86=$BUILD/x86_64                # the Intel half
OUT=$BUILD/package                     # the universal app, the background, the DMG
APP=HiDefRadio.app                     # the app as the build makes it
PKG_APP="HiDef Radio.app"              # the app as the package holds it (see above)
PROG=Contents/MacOS/HiDefRadio         # the program inside the bundle
BETA=${BETA:-1}                        # "beta 1" in the DMG's names (BETA=2 sh macos/package.sh ...)
PACKAGING=$REPO/macos/packaging        # the background's script, dmgbuild's settings and pins
VENV=$BUILD/dmgbuild-venv              # dmgbuild's own Python, made on the first run

# One half: configure (Release, Ninja - the same command as every test build; for the Intel half
# with the architecture added), then build everything from scratch. The build's output is kept in
# a log next to the build (build-<name>.log) and searched for warnings: the compilers' and the
# linker's "warning:" lines and CMake's "CMake Warning" blocks - all but one: FFTW's own
# `cmake_minimum_required` (core/external/fftw/CMakeLists.txt, third-party, untouched) makes CMake
# 4 print a "CMake Warning (deprecated)" on every configure. It has never counted (STATUS.md, since
# step 1: "the only CMake notice is FFTW's own"), so exactly that line - that file, line 1 - is left
# out; any other CMake warning, FFTW's included, still stops the script.
FFTW_NOTICE='CMake Warning (deprecated) at .*/core/external/fftw/CMakeLists.txt:1 (cmake_minimum_required)'
build_half() {    # $1 = name for the messages, $2 = build folder, $3... = extra cmake arguments
    name=$1; dir=$2; shift 2
    log=$OUT/build-$name.log
    echo "== $name: configuring and building from scratch ($dir)"
    # "$@" is empty for the Apple silicon half; with `set -u`, ${1+"$@"} keeps an empty list legal
    # in the oldest sh too.
    cmake -S "$REPO/macos" -B "$dir" -G Ninja -DCMAKE_BUILD_TYPE=Release ${1+"$@"} > "$log" 2>&1 \
        || { tail -30 "$log"; echo "package.sh: $name: cmake's configure failed (log: $log)" >&2; exit 1; }
    cmake --build "$dir" --clean-first >> "$log" 2>&1 \
        || { tail -30 "$log"; echo "package.sh: $name: the build failed (log: $log)" >&2; exit 1; }
    warnings=$(grep -i -E 'warning:|CMake Warning' "$log" | grep -c -v -e "$FFTW_NOTICE" || true)
    if [ "$warnings" != 0 ]; then
        grep -i -E 'warning:|CMake Warning' "$log" | grep -v -e "$FFTW_NOTICE" | head -20
        echo "package.sh: $name: $warnings warning(s) - the rule is 0 (log: $log)" >&2
        exit 1
    fi
    echo "   $name: built, 0 warnings"
}

rm -rf "$OUT"
mkdir -p "$OUT"

# 1. The two halves.
build_half "Apple silicon (arm64)" "$BUILD"
build_half "Intel (x86_64)" "$BUILD_X86" -DCMAKE_OSX_ARCHITECTURES=x86_64

# Each half must hold exactly its own architecture - a wrong cache (an old configure without
# CMAKE_OSX_ARCHITECTURES, say) would otherwise give two arm64 halves and a "universal" app
# without Intel.
[ "$(lipo -archs "$BUILD/$APP/$PROG")" = arm64 ] \
    || { echo "package.sh: the Apple silicon half is not arm64 only" >&2; exit 1; }
[ "$(lipo -archs "$BUILD_X86/$APP/$PROG")" = x86_64 ] \
    || { echo "package.sh: the Intel half is not x86_64 only" >&2; exit 1; }

# 2. The two bundles must be the same apart from the program and its signature (_CodeSignature,
# which covers the program): same Info.plist (version, build), same resources.
# Assets.car (the icon catalog, made by Apple's actool) is never the same file twice, even from the
# same icon: each run writes its own timestamp, names every image after a fresh random ID and its
# own process number, and those names go into the images' checksums (seen for build 79: same
# images, same sizes, same 1,918,696 bytes - only Timestamp, RenditionName and SHA1Digest
# differed). So it is compared by its listing (`assetutil --info`: every image, its size, scale,
# pixels, appearance) without those three fields; every other file byte for byte. The universal
# app carries the Apple silicon half's catalog.
if ! diff -r -x MacOS -x _CodeSignature -x Assets.car "$BUILD/$APP" "$BUILD_X86/$APP" > "$OUT/halves.diff"; then
    head -20 "$OUT/halves.diff"
    echo "package.sh: the two halves' bundles differ (list: $OUT/halves.diff)" >&2
    exit 1
fi
car_listing() {    # $1 = the app; the icon catalog's listing, without the fields each run changes
    assetutil --info "$1/Contents/Resources/Assets.car" \
        | grep -v -E '"(Timestamp|RenditionName|SHA1Digest)"'
}
car_listing "$BUILD/$APP" > "$OUT/assets-arm64.txt"
car_listing "$BUILD_X86/$APP" > "$OUT/assets-x86_64.txt"
if ! diff "$OUT/assets-arm64.txt" "$OUT/assets-x86_64.txt" > "$OUT/halves.diff"; then
    head -20 "$OUT/halves.diff"
    echo "package.sh: the two halves' icon catalogs differ (list: $OUT/halves.diff)" >&2
    exit 1
fi
rm -f "$OUT/halves.diff" "$OUT/assets-arm64.txt" "$OUT/assets-x86_64.txt"

# The universal app: the Apple silicon bundle copied (ditto keeps everything a bundle can hold -
# links, extended attributes), then its program replaced by the joined one.
echo "== joining the two programs into one universal app ($OUT/$PKG_APP)"
ditto "$BUILD/$APP" "$OUT/$PKG_APP"
lipo -create "$BUILD/$APP/$PROG" "$BUILD_X86/$APP/$PROG" -output "$OUT/$PKG_APP/$PROG"

# 3. Signed again, ad-hoc (see above).
codesign --force --sign - "$OUT/$PKG_APP"

# 4. The checks. lipo lists the architectures in the file's own order, so each is looked for on
# its own.
archs=$(lipo -archs "$OUT/$PKG_APP/$PROG")
case " $archs " in *" arm64 "*) ;; *) echo "package.sh: arm64 missing ($archs)" >&2; exit 1 ;; esac
case " $archs " in *" x86_64 "*) ;; *) echo "package.sh: x86_64 missing ($archs)" >&2; exit 1 ;; esac
codesign --verify --strict --verbose=1 "$OUT/$PKG_APP"
plist=$OUT/$PKG_APP/Contents/Info.plist
version=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$plist")
build=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$plist")
echo "== universal app: $OUT/$PKG_APP - version $version, build $build, architectures: $archs, signed ad-hoc"

# 5. The DMG window's background, drawn for this app (its icon goes into the previews too -
# preview-light.png / preview-dark.png beside it, to look at; not packaged). The script prints the
# icon names' contrast and stops below 3:1.
BG=$OUT/background
echo "== drawing the DMG window's background ($BG)"
swift "$PACKAGING/make_background.swift" "$BG" "$OUT/$PKG_APP"
tiffutil -cathidpicheck "$BG/background.png" "$BG/background@2x.png" -out "$BG/background.tiff"

# 6. dmgbuild's venv: made once, again only when the pins change (a copy of requirements.txt is
# kept in it to compare). `python3` is the one on the PATH (Homebrew's, 3.15 on the Mac;
# dmgbuild 1.6.7 needs 3.10 or later). pip installs exactly the pinned wheels: --require-hashes
# (each file's sha256 must match), --only-binary :all: (wheels only - nothing built or run at
# install time), --no-deps (nothing beyond the list).
if [ ! -x "$VENV/bin/dmgbuild" ] || ! cmp -s "$PACKAGING/requirements.txt" "$VENV/requirements.txt"; then
    echo "== making dmgbuild's venv ($VENV)"
    rm -rf "$VENV"
    python3 -m venv "$VENV"
    "$VENV/bin/python" -m pip install --quiet --disable-pip-version-check \
        --require-hashes --only-binary :all: --no-deps -r "$PACKAGING/requirements.txt"
    cp "$PACKAGING/requirements.txt" "$VENV/requirements.txt"
fi

# The DMG: dmgbuild makes a writable image, copies the app and the Applications link in, writes
# the window's layout (.DS_Store) and the hidden background, then converts it to the compressed
# read-only image (UDZO) - see dmg_settings.py. It mounts the image while working, so a volume
# may flash up in Finder for a moment.
DMG=$OUT/HiDefRadio-$version-beta$BETA-mac.dmg
VOLUME="HiDef Radio $version beta $BETA"
echo "== making the DMG ($DMG, volume \"$VOLUME\")"
rm -f "$DMG"
"$VENV/bin/dmgbuild" -s "$PACKAGING/dmg_settings.py" \
    -D app="$OUT/$PKG_APP" -D background="$BG/background.tiff" "$VOLUME" "$DMG"

# 7. The DMG's own checksum (hdiutil verify), and its size.
hdiutil verify -quiet "$DMG"
echo "== done: $DMG ($(du -h "$DMG" | cut -f1 | tr -d ' ')) - $PKG_APP $version, build $build, $archs"

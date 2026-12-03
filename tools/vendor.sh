#!/bin/sh
# vendor.sh - puts a library into core/external/<lib> exactly as its pin in core/external/PINS.md
# says (macOS port, step 0b-5). One pin per library, in one place: to update a library, change
# its line in PINS.md, run this, and read `git diff core/external/<lib>`.
#
#   tools/vendor.sh <lib>        e.g.  tools/vendor.sh rtl-sdr-blog
#   tools/vendor.sh all          every library, in PINS.md's order (nrsc5 before faad2)
#
# For one library it:
#   1. reads the library's line between the "pins: start" / "pins: end" markers in PINS.md:
#        <lib>  git  <repository URL>  <commit hash>   [patch=<file>]
#        <lib>  tar  <archive URL>     <SHA-256>       [patch=<file>]
#   2. gets the source. git: fetches exactly that commit (a commit hash can't change) and takes
#      its files as `git archive` gives them. tar: downloads the release archive and checks its
#      SHA-256; CACHE=<folder> = take the archive from that folder if it is there (still
#      checked), instead of downloading it again;
#   3. keeps it the way this repo keeps vendored code: text files with Windows line endings
#      (CRLF) get plain LF, and no file is executable (git has every vendored file as 644);
#   4. applies our patch, if the line names one (patch -p1; the path is from core/external/);
#   5. replaces core/external/<lib> with the result;
#   6. warns about files that git would IGNORE there: a .gitignore inside a library can hide
#      files the build needs (rtl-sdr-blog's *.cmake were never committed until 0b-5). Add
#      those with `git add -f`.
# It never commits anything. It stops if core/external/<lib> has uncommitted changes, so local
# edits can't be lost (FORCE=1 = go on anyway).
#
# Needs: git, curl, tar, patch, perl, and shasum (macOS) or sha256sum (Linux).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
EXT=$REPO/core/external
PINS=$EXT/PINS.md

[ $# -eq 1 ] || { echo "usage: tools/vendor.sh <lib> | all   (the libraries: core/external/PINS.md)" >&2; exit 2; }

# The pin lines: what is between the markers, without the markers, the ``` fences, comment
# lines (#) and blank lines.
pins() {
    sed -n '/<!-- pins: start -->/,/<!-- pins: end -->/p' "$PINS" |
        grep -v -e '^<!--' -e '^```' -e '^ *#' -e '^ *$'
}

sha256() {
    if command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | cut -c1-64
    else sha256sum "$1" | cut -c1-64; fi
}

vendor() {
    lib=$1
    line=$(pins | awk -v l="$lib" '$1 == l')
    [ -n "$line" ] || { echo "vendor.sh: no pin for '$lib' in $PINS" >&2; exit 1; }
    # shellcheck disable=SC2086
    set -- $line
    kind=$2; url=$3; ref=$4; patch=
    case "$5" in patch=*) patch=${5#patch=} ;; esac
    dest=$EXT/$lib
    if [ -z "$FORCE" ] && [ -n "$(git -C "$REPO" status --porcelain -- "$dest")" ]; then
        echo "vendor.sh: core/external/$lib has uncommitted changes - commit them first (or FORCE=1)" >&2
        exit 1
    fi
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/vendor.XXXXXX")
    src=$tmp/src
    mkdir -p "$src"
    echo "== $lib: $kind $url $ref"

    # 2. the source
    case $kind in
    git)
        git init -q "$tmp/git"
        git -C "$tmp/git" fetch -q --depth 1 "$url" "$ref"
        got=$(git -C "$tmp/git" rev-parse FETCH_HEAD)
        [ "$got" = "$ref" ] || { echo "vendor.sh: asked for $ref, got $got" >&2; exit 1; }
        git -C "$tmp/git" archive FETCH_HEAD | tar -xf - -C "$src"
        ;;
    tar)
        file=$(basename "$url")
        if [ -n "$CACHE" ] && [ -f "$CACHE/$file" ]; then cp "$CACHE/$file" "$tmp/$file"
        else curl -fsSL -o "$tmp/$file" "$url"; fi
        sum=$(sha256 "$tmp/$file")
        [ "$sum" = "$ref" ] || { echo "vendor.sh: $file has SHA-256 $sum, the pin says $ref" >&2; exit 1; }
        mkdir -p "$tmp/x"
        tar -xf "$tmp/$file" -C "$tmp/x"
        # A release archive holds one top folder (fftw-3.3.10/ ...): its contents are the source.
        set -- "$tmp/x"/*
        { [ $# -eq 1 ] && [ -d "$1" ]; } || { echo "vendor.sh: $file doesn't hold exactly one top folder" >&2; exit 1; }
        (cd "$1" && tar -cf - .) | tar -xf - -C "$src"
        ;;
    *)
        echo "vendor.sh: unknown kind '$kind' for $lib (git or tar)" >&2
        exit 1
        ;;
    esac

    # 3. this repo's way: LF line endings in text files (grep -I skips binary files), and
    # nothing executable
    cr=$(printf '\r')
    (cd "$src" && grep -rlI "$cr" . 2>/dev/null | while IFS= read -r f; do perl -pi -e 's/\r\n/\n/g' "$f"; done) || true
    find "$src" -type f -exec chmod a-x {} +

    # 4. our patch
    if [ -n "$patch" ]; then
        [ -f "$EXT/$patch" ] || { echo "vendor.sh: patch $patch not found in core/external" >&2; exit 1; }
        (cd "$src" && patch -p1 -s < "$EXT/$patch")
        echo "   patched with $patch"
    fi

    # 5. into core/external/<lib>
    rm -rf "$dest"
    mkdir -p "$dest"
    (cd "$src" && tar -cf - .) | tar -xf - -C "$dest"
    rm -rf "$tmp"

    # 6. files git would ignore
    ignored=$(git -C "$REPO" status --porcelain --ignored -- "$dest" | sed -n 's/^!! //p')
    if [ -n "$ignored" ]; then
        echo "   WARNING: git ignores these files in core/external/$lib (a .gitignore in the library);"
        echo "   add the ones the build needs with git add -f:"
        echo "$ignored" | sed 's/^/     /'
    fi
    echo "   done: $(git -C "$REPO" status --porcelain -- "$dest" | wc -l | tr -d ' ') changed path(s) in git status - see git diff core/external/$lib"
}

if [ "$1" = all ]; then
    for l in $(pins | awk '{print $1}'); do vendor "$l"; done
else
    vendor "$1"
fi

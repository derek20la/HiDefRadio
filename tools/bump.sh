#!/bin/sh
# bump.sh - raises the build number in version.properties to the next free one (macOS port, the
# version step).
#
# ONE build-number counter for everything - both apps, both branches, test builds and releases:
# it goes up by one for every build that goes onto a device (a phone test, a Mac test, a release),
# and a number is never used twice, so "build 47" always means one exact commit. The next number
# is therefore 1 + the highest of: this checkout and every branch, here and on GitHub
# (fetched first, to see what the other machine pushed).
#
#   tools/bump.sh        writes it into version.properties (commit it with the step it numbers)
#   tools/bump.sh -n     only says which number it would take
#
# A branch that has no version.properties yet (main, until the port is merged into it) is read
# from its app/build.gradle.kts: the "versionCode = N" line itself - not the comment above it,
# which also says "versionCode". It never commits anything.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
FILE=$REPO/version.properties
DRY=
case "$1" in
    -n) DRY=1 ;;
    "") ;;
    *) echo "usage: tools/bump.sh [-n]" >&2; exit 2 ;;
esac

# The BUILD line's number, from text on stdin (CR from a Windows checkout removed).
build_line() { tr -d '\r' | sed -n 's/^BUILD=[[:space:]]*\([0-9][0-9]*\).*/\1/p' | head -1; }

# The build number in a git ref: its version.properties, else its Gradle versionCode line.
# Empty = the ref doesn't exist here.
build_in() {
    if git -C "$REPO" cat-file -e "$1:version.properties" 2>/dev/null; then
        git -C "$REPO" show "$1:version.properties" | build_line
    else
        git -C "$REPO" show "$1:app/build.gradle.kts" 2>/dev/null | tr -d '\r' |
            sed -n 's/^[[:space:]]*versionCode[[:space:]]*=[[:space:]]*\([0-9][0-9]*\).*/\1/p' | head -1
    fi
}

git -C "$REPO" fetch -q origin || echo "bump.sh: git fetch failed - using what this checkout already knows" >&2

here=$(build_line < "$FILE")
[ -n "$here" ] || { echo "bump.sh: no BUILD=<number> line in $FILE" >&2; exit 1; }
highest=$here
echo "build numbers seen:"
printf '  %-18s %s\n' "this checkout" "$here"
# Every branch, here and on GitHub (2026-12-11: dev branches such as gain-test-1.5.2 build for
# devices too, and the fixed list main / macos-port didn't see them - build 82 was used twice).
for ref in $(git -C "$REPO" for-each-ref --format='%(refname:short)' refs/heads refs/remotes/origin | grep -Ev '^origin$|/HEAD$'); do
    n=$(build_in "$ref")
    printf '  %-18s %s\n' "$ref" "${n:--}"
    if [ -n "$n" ] && [ "$n" -gt "$highest" ]; then highest=$n; fi
done
next=$((highest + 1))

if [ -n "$DRY" ]; then
    echo "next build number: $next (not written: -n)"
    exit 0
fi
# Only the digits change, so the file keeps its line endings.
perl -pi -e "s/^BUILD=[0-9]+/BUILD=$next/" "$FILE"
echo "version.properties: BUILD=$next (was $here) - commit it with the step it numbers"

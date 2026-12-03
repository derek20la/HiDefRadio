#!/bin/sh
# Harness only (macOS port, step 2a-1): the GainKeeper comparison - the app's Kotlin GainKeeper
# and the engine's C++ port (core/src/gainkeeper.hpp), side by side on the same readings, tick for
# tick (gainkeeperdiff.py; see its top). Every answer must be the same.
#
#   cd tools/harness && sh gainkeeperdiff.sh [runs] [first seed]       (default 300 runs from seed 1)
#
# Needs: kotlinc and java (KOTLINC= / JAVA_HOME=; by default the ones inside Android Studio on a
# Mac), clang++ (or CXX=), python3.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
AS="/Applications/Android Studio.app/Contents"
KOTLINC=${KOTLINC:-"$AS/plugins/Kotlin/kotlinc/bin/kotlinc"}
JAVA_HOME=${JAVA_HOME:-"$AS/jbr/Contents/Home"}
export JAVA_HOME
CXX=${CXX:-clang++}
B=$HERE/build/gainkeeperdiff
mkdir -p "$B"

# The Kotlin side: the app's GainKeeper.kt as it is, with the driver.
"$KOTLINC" -nowarn "$REPO/app/src/main/java/io/github/derek20la/hidefradio/GainKeeper.kt" \
    "$HERE/gainkeeperdiff.kt" -include-runtime -d "$B/gainkeeperdiff.jar" 2>&1 | grep -v '^warning' || true
[ -f "$B/gainkeeperdiff.jar" ] || { echo "the Kotlin side did not build" >&2; exit 1; }
# The C++ side: the port, with the driver. No contraction of a*b+c into one instruction (the JVM
# never does it) - there is none in the watchdog, but this makes sure.
"$CXX" -std=c++17 -O2 -Wall -Wextra -ffp-contract=off -I "$REPO/core/src" "$HERE/gainkeeperdiff.cpp" -o "$B/gainkeeperdiff"

python3 "$HERE/gainkeeperdiff.py" "\"$JAVA_HOME/bin/java\" -jar \"$B/gainkeeperdiff.jar\"" "\"$B/gainkeeperdiff\"" "$@"

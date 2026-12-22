#!/bin/sh
# gainsets.sh - the auto-gain's pick on a gain sweep, 16 tunes 0.5 s apart (GAINFILES, see README).
#
#   sh gainsets.sh <folder> [set ...]
#
# A sweep = the app's recordings <set>_sweep<tag><n>_<gain>dB[...].cu8, one per manual gain (the
# _auto ones are skipped). No set given = every set in the folder. Per set: GAINFILES gets one
# file per gain (the lowest sweep number wins when a gain was recorded twice), GAINSTEPS=files,
# and apptest tunes with GAIN=auto at GAINSTART 0, 0.5 ... 7.5 s (virtual time, IQSTEP=1).
# Prints one line per set: the set, its gains, the 16 picks (dB) and the most common pick.
# The frequency comes from the set name (<MHz>FM... or <kHz>AM...).
#
# NOBUILD=1 is assumed: build/apptest must exist (sh build.sh).  TUNES=16  STEP=0.5  SECS=3
# JOBS=4 = tunes run at once.  LOGS=<folder> = keep each tune's log there.  START=0 = the first
# tune's GAINSTART.  GAINLOOP=1 (see rtl_stub.c) with SECS=30 lets stage 2 finish on 15 s files.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
APP=$HERE/build/apptest
[ -x "$APP" ] || { echo "no $APP - run sh build.sh first" >&2; exit 1; }
[ -n "$1" ] && [ -d "$1" ] || { echo "usage: sh gainsets.sh <folder> [set ...]" >&2; exit 1; }
DIR=$(cd "$1" && pwd); shift
TUNES=${TUNES:-16}; STEP=${STEP:-0.5}; SECS=${SECS:-3}; JOBS=${JOBS:-4}; START=${START:-0}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/gainsets.XXXXXX"); trap 'rm -rf "$TMP"' EXIT

# every set in the folder that has manual-gain sweep files
if [ $# -eq 0 ]; then
    set -- $(ls "$DIR" | sed -n 's/^\(.*\)_sweep[A-Za-z]*[0-9][0-9]*_[0-9.]*dB.*\.cu8$/\1/p' | sort -u)
fi

for S in "$@"; do
    # "<n> <tenths> <file>" per sweep file, lowest sweep number first; keep the first file per gain
    ls "$DIR" | sed -n "s/^\($S\)_sweep[A-Za-z]*\([0-9][0-9]*\)_\([0-9.]*\)dB.*\.cu8\$/\2 \3 &/p" |
        awk '{ t = int($2 * 10 + 0.5); f = $0; sub(/^[^ ]+ [^ ]+ /, "", f); print $1, t, f }' |
        sort -n -k1,1 | awk '!seen[$2]++' | sort -n -k2,2 > "$TMP/files"
    N=$(wc -l < "$TMP/files" | tr -d ' ')
    if [ "$N" -lt 2 ]; then echo "$S | fewer than 2 gains - skipped"; continue; fi
    GF=$(awk -v d="$DIR" '{ f = $0; sub(/^[^ ]+ [^ ]+ /, "", f); printf "%s%s:%s/%s", (NR > 1 ? "," : ""), $2, d, f }' "$TMP/files")
    GAINS=$(awk '{ printf "%s%.1f", (NR > 1 ? " " : ""), $2 / 10 }' "$TMP/files")
    case $S in
        *FM*) HZ=$(echo "$S" | sed 's/FM.*//' | awk '{ printf "%d", $1 * 1000000 + 0.5 }') ;;
        *AM*) HZ=$(echo "$S" | sed 's/AM.*//' | awk '{ printf "%d", $1 * 1000 + 0.5 }') ;;
        *) echo "$S | no FM/AM in the name - skipped"; continue ;;
    esac
    i=0; : > "$TMP/starts"
    while [ $i -lt "$TUNES" ]; do echo "$i $(awk -v i=$i -v s="$STEP" -v b="$START" 'BEGIN { print b + i * s }')" >> "$TMP/starts"; i=$((i + 1)); done
    export GAINFILES="$GF" GAINSTEPS=files GAIN=auto IQSTEP=1 GAINFILES_QUIET=1 APP HZ SECS TMP
    xargs -P "$JOBS" -L 1 sh -c 'GAINSTART=$1 "$APP" "$HZ" 0 "$SECS" > "$TMP/log$0" 2>&1 || true' < "$TMP/starts"
    unset GAINFILES
    PICKS=""; i=0
    while [ $i -lt "$TUNES" ]; do
        p=$(sed -n -e 's/.*auto-gain.*: chose \([0-9.]*\) dB.*/\1/p' \
                   -e 's/.*auto-gain.*staying with \([0-9.]*\) dB.*/\1/p' \
                   -e 's/.*auto-gain.*no HD sidebands - \([0-9.]*\) dB.*/\1/p' \
                   -e 's/.*auto-gain.*every gain tried clips - \([0-9.]*\) dB.*/\1/p' "$TMP/log$i" | tail -1)
        PICKS="$PICKS ${p:-?}"
        [ -n "$LOGS" ] && { mkdir -p "$LOGS"; cp "$TMP/log$i" "$LOGS/$S.tune$i.log"; }
        i=$((i + 1))
    done
    TOP=$(echo $PICKS | tr ' ' '\n' | sort | uniq -c | sort -rn -k1,1 | head -1 | awk '{ print $2 " x" $1 }')
    echo "$S | gains $GAINS | picks$PICKS | most $TOP"
done

#!/bin/sh
# stalltest.sh - what iq::TcpSource does when an rtl_tcp server goes silent (1.5.2). Builds
# stalltest.cpp with the thread sanitizer and runs every case at once, each with its own
# rtltcp_stall.py. About 20 s. PORT=12460 = the first of six local ports.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
PORT=${PORT:-12460}
B=$HERE/build; mkdir -p "$B"
clang++ -std=c++17 -O1 -g -fsanitize=thread -I "$HERE/../../core/src" "$HERE/stalltest.cpp" -o "$B/stalltest" -lpthread
one() {
    p=$1; name=$2; shift 2
    python3 "$HERE/rtltcp_stall.py" "$p" "$@" > "$B/stall-$name.log" 2>&1 & s=$!
    n=0; until grep -q listening "$B/stall-$name.log"; do n=$((n + 1)); [ $n -gt 50 ] && break; sleep 0.1; done
    if "$B/stalltest" "$p" "$name" > "$B/stall-$name.out" 2>&1; then r=0; else r=1; fi
    kill $s 2>/dev/null; return $r
}
one $PORT         pauses  play:2+quiet:1+play:1+quiet:2+play:1+quiet:3+play & a=$!
one $((PORT + 1)) silent  play:1+quiet & b=$!
one $((PORT + 2)) drip    play:1+drip:30 & c=$!
one $((PORT + 3)) idle    play:0.5+quiet & d=$!
one $((PORT + 4)) close   play:1+close & e=$!
one $((PORT + 5)) nohello nohello & f=$!
bad=0; for p in $a $b $c $d $e $f; do wait $p || bad=1; done
cat "$B"/stall-*.out | grep -v "^rtl_tcp\|HiDefRadio-native"
[ $bad = 0 ] && echo "stalltest: all ok" || { echo "stalltest: FAILED"; exit 1; }

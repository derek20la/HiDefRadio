// Harness only (macOS port, step 2a-1): one side of the GainKeeper comparison - the app's Kotlin
// GainKeeper (tools/harness/GainKeeper.kt; the app's until build 46), driven by lines on stdin. The other side is
// gainkeeperdiff.cpp (core/src/gainkeeper.hpp, the C++ port); gainkeeperdiff.py runs both in
// lockstep and checks that every answer is the same. Built and run by gainkeeperdiff.sh.
//
// The lines (numbers as text; the floats are parsed by Float.parseFloat - as strtof does in C++,
// both round the same text to the same float):
//   S <step> <step> ...      a new GainKeeper with these gain steps (tenths of a dB); no answer
//   R <nowMs>                restart(nowMs)
//   T <nowMs> <gain> <peak> <locked> <merCount> <merLower> <merUpper> <sweepChose> <fm>
//     <hdDecoding> <quietDb> <am> <berCount> <ber> <amByHd> <amSnrDb>           tick(...)
//     (the booleans are 1 / 0)
// Every R and T is answered with one line - the tick's answer (R: -1) and everything the app
// reads from the keeper, whole numbers only (so printing can't differ):
//   <answer> <tryingTo> <walking> <berTrying> <gainTrusted> <stableForMs> <downs> <ups>
//   <lastFrom> <lastTo> <lastAtMs> <tries> <kept>
import io.github.derek20la.hidefradio.GainKeeper

fun main() {
    var keeper: GainKeeper? = null
    val out = System.out.bufferedWriter()
    while (true) {
        val line = readLine() ?: break
        val f = line.trim().split(' ')
        when (f[0]) {
            "S" -> keeper = GainKeeper(f.drop(1).filter { it.isNotEmpty() }.map { it.toInt() }.toIntArray())
            "R", "T" -> {
                val k = keeper ?: error("no S line yet")
                val now = f[1].toLong()
                val answer = if (f[0] == "R") {
                    k.restart(now)
                    -1
                } else {
                    k.tick(now, f[2].toInt(), f[3].toFloat(), f[4] == "1", f[5].toInt(), f[6].toFloat(), f[7].toFloat(),
                           sweepChose = f[8] == "1", fm = f[9] == "1", hdDecoding = f[10] == "1", quietDb = f[11].toFloat(),
                           am = f[12] == "1", berCount = f[13].toInt(), ber = f[14].toFloat(), amByHd = f[15] == "1",
                           amSnrDb = f[16].toFloat())
                }
                fun b(v: Boolean) = if (v) 1 else 0
                out.write("$answer ${k.tryingTo} ${b(k.walking)} ${b(k.berTrying)} ${b(k.gainTrusted)} ${k.stableForMs(now)} " +
                          "${k.downs} ${k.ups} ${k.lastFrom} ${k.lastTo} ${k.lastAtMs} ${k.tries} ${k.kept}\n")
                out.flush()
            }
            else -> error("unknown line: $line")
        }
    }
    out.flush()
}

// ProgramWish.swift - "a favorite asked for program P on the station that is tuned - what now?"
// (macOS port, step 2e-1): the Android app's ProgramWish.kt (build 39b), line for line, its notes
// carried over. Radio.swift's wanted program asks 5 times a second until the answer is final.
// Plain Swift, so it can be checked on its own (STATUS.md, 2e-1).
//
// THE BUG IT FIXED ON ANDROID (seen on 105.1 at a test site, no HD reception): tap an HD4
// favorite, then the HD1 favorite of the same frequency - HD1 stayed silent at "Searching for
// HD...", the Blend row still said "sub-channel plays live". The old rule was "switch once the
// program is on the air" for EVERY program. But without HD nothing is ever "on the air", HD1
// included - so the engine was never told to leave HD4, and after 30 s the wait gave up.
//
// The rules now:
//  - HD1 needs no waiting. It is what a fresh tune plays: the analog signal now, the HD when
//    it comes (the blend). Select it at once.
//  - HD2+ that IS on the air: select it.
//  - HD2+ while NO program is known yet (no HD decoded so far): select it at once too and
//    keep waiting - silence while searching, exactly as when the favorite is tuned from
//    another frequency (the tune selects it right after the stream starts). So the same click
//    does the same thing whatever was tuned before. If it never appears, the wait falls back
//    to HD1.
//  - HD2+ that is NOT among the programs the station is known to send: leave things as they
//    are and keep waiting (the list may still be growing; HD4 shows up later than HD1-3).

enum ProgramWish {
    /// What to do now. select: tell the engine to play the wanted program; done: stop asking.
    struct Answer: Equatable, Sendable {
        let select: Bool
        let done: Bool
    }

    /// wanted = the program asked for (0 = HD1); playing = the one the engine plays now;
    /// onAir = the programs decoded from the station so far (empty = no HD yet).
    static func decide(_ wanted: Int, _ playing: Int, _ onAir: [Int]) -> Answer {
        let there = wanted == 0 || onAir.contains(wanted)
        let select = wanted != playing && (there || onAir.isEmpty)
        return Answer(select: select, done: there)
    }
}

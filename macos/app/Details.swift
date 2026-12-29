// Details.swift - what the signal details pane and the signal line say (macOS port, step 2b-3):
// MainActivity's signalDetails() with its row helpers, and its signal line (updateSignal() with
// analogLine / analogAmLine / hdInBrackets), ported from Kotlin row for row and word for word, so
// the Mac and an Android tablet say the same about the same signal. (MainActivity explains each
// row at length; the comments here are short.)
//
// Floats are formatted as Kotlin formats them (String(format:) - always a dot); whole numbers are
// written straight into the text.

import Foundation

enum Details {
    /// One row of the table: name | value. `warning` = the value says "overload!" (shown red).
    struct Row: Sendable {
        let name: String
        let value: String
        var warning: Bool {
            value.contains(Details.overloadManual) || value.contains(Details.overloadAuto) ||
                value.contains(Details.overloadDirect)
        }
    }

    // strings.xml (the Android app's texts)
    static let overloadManual = "overload! Lower the gain"
    static let overloadAuto = "overload! Lowering the gain…"      // M10c: auto gain fixes it itself
    static let overloadDirect = "overload! Try a shorter antenna"
    static let gainDirect = "none - direct sampling (the tuner is bypassed on AM)"
    static let gainNoEffect = "no effect - the server's dongle is probably in direct sampling"

    // MainActivity's limits
    static let overloadDbfs: Float = -1.0         // near 0 dBFS the dongle's converter is at its limit
    static let amOverloadDbfs: Float = -0.5       // build 42: AM's own (a real clip only)
    static let quietNoiseDb: Float = 15           // 9k: FM quieting below this = "noise" (red) ...
    static let quietWeakDb: Float = 25            // ... below this = "weak" (amber)
    static let quietBarsDb: [Float] = [15, 20, 28, 36, 44]      // one S-meter bar per threshold
    static let amNoiseDb: Float = 15              // build 19: AM carrier-to-noise, the same way
    static let amWeakDb: Float = 25
    static let amBarsDb: [Float] = [15, 20, 28, 36, 44]
    static let amAcquireMs = 2_500                // the AM carrier search's first FFT + the PLL settling

    static func overloaded(_ s: Signal) -> Bool {
        s.peakDbfs > (s.am ? amOverloadDbfs : overloadDbfs)
    }

    private static func f(_ format: String, _ args: CVarArg...) -> String {
        String(format: format, arguments: args)
    }

    // ================================= the table (signalDetails) =================================

    /// All the numbers, nrsc5-dui style. running = the radio is on; weak = Radio.weak;
    /// soundMs = Radio.soundMs; watch = the gain watchdog's last answer; nowMs = Radio.nowMs().
    /// freqHz = the tuned frequency, Radio.freqHz (step 2c: for the "Station" row).
    static func rows(running: Bool, s: Signal, freqHz: Int, weak: String?, soundMs: Int, watch: GainWatch?,
                     nowMs: Int64, rbds: Bool) -> [Row] {
        if !running { return [Row(name: "Radio", value: "off")] }
        // Build 50: no reading yet - a tune is under way (its defaults would say "off (Digital only)").
        if s.isNone { return [Row(name: "Radio", value: "tuning…")] }
        // M10c: auto also says how it found its start - remembered, or searched (and how long).
        let gain: String
        if s.direct { gain = gainDirect }                                   // 14c
        else if s.gainNoEffect { gain = gainNoEffect }                      // build 32
        else if s.gainDb < 0 { gain = "tuner AGC" }
        else if !s.gainAuto { gain = f("%.1f dB (manual)", s.gainDb) }
        else if s.gainRemembered { gain = f("%.1f dB (auto, remembered)", s.gainDb) }
        else if s.gainSearchMs >= 0 { gain = f("%.1f dB (auto, searched in ", s.gainDb) + "\(s.gainSearchMs) ms)" }
        else { gain = f("%.1f dB (auto)", s.gainDb) }
        let overload = s.direct || s.gainNoEffect ? overloadDirect : s.gainAuto ? overloadAuto : overloadManual
        let kbps = s.kbps > 0 ? f("%.1f kbps", s.kbps) : "-"
        // Build 9: in Auto the HD search rests on a station without HD.
        let rest = s.hdSearch == "rest" ? " - resting, next look in \(s.hdLookIn) s"
                 : s.hdSearch == "look" ? " - looking again…" : ""
        let state: String
        if s.holding { state = "holding (sync lost a moment ago)" }
        else if s.locked {
            state = "synced" + (s.mode.isEmpty ? "" : ", mode \(s.mode)") + (weak.map { " - weak (\($0))" } ?? "")
        }
        else if s.everSynced { state = "lost\(rest)" }
        else if s.hdResting { state = "no HD found\(rest)" }
        else { state = "searching" }

        var rows = stationRow(s, freqHz)
        rows += [
            Row(name: "Sync", value: state),
            Row(name: "MER", value: s.am ? amMer(s)
                                         : f("lower %.1f dB, upper %.1f dB", s.merLower, s.merUpper)),
            Row(name: "BER", value: "now \(Signal.percent(s.ber, 4)), avg \(Signal.percent(s.berAvg, 4))\n" +
                                    "min \(Signal.percent(s.berMin, 4)), max \(Signal.percent(s.berMax, 4))"),
        ]
        rows += p3Row(s)
        rows += [
            Row(name: "Audio", value: "\(kbps), CRC errors \(s.crcErrors)"),
        ]
        rows += analogRow(s) + rdsRow(s, rbds: rbds) + alignRow(s) + blendRow(s)
        rows.append(Row(name: "Gain", value: gain))
        rows += watchdogRow(s, watch, nowMs: nowMs)
        rows += [
            Row(name: "Peak", value: f("%.1f dBFS", s.peakDbfs) + (overloaded(s) ? " - \(overload)" : "")),
            Row(name: "Offset", value: "\(s.offsetHz) Hz"),
            Row(name: "Tuning", value: "sync after \(Signal.seconds(s.syncMs)), audio after \(Signal.seconds(s.audioMs))\n" +
                                       "sound after \(Signal.seconds(soundMs))"),
        ]
        return rows
    }

    /// 13b: who the station is, from the built-in FCC list (Stations.swift; on the Mac since step 2c):
    ///   "KGB-FM · Springfield, IL
    ///    50 kW, class B, HAAT 150 m, HD"
    /// (HAAT = antenna height above average terrain; HD = the FCC has an HD Radio
    /// notification on file.) The station is looked up by its call letters - from
    /// HD Radio or from RDS - among the stations licensed on this frequency. A call
    /// from RDS that is licensed on ANOTHER frequency is a translator or booster
    /// carrying that station:
    ///   "KUSC · Springfield, IL
    ///    licensed on 91.5 FM - relayed here"
    /// No row until call letters are known. freqHz = the tuned frequency (Android:
    /// RadioService.freqHz).
    static func stationRow(_ s: Signal, _ freqHz: Int) -> [Row] {
        // (Kotlin's isNotBlank(): not empty and not only spaces)
        func notBlank(_ text: String) -> Bool { !text.allSatisfy(\.isWhitespace) }
        // Whose call letters? The station you HEAR: where the HD belongs to another
        // station than the analog (Signal.otherHd), the analog's while the analog plays.
        let fromRds = [s.rdsCall, s.hdSameCall].filter(notBlank)
        let names = s.hearsOther ? fromRds : [s.station].filter(notBlank) + fromRds
        for name in names {
            guard let st = Stations.find(freqHz, name) else { continue }
            let directional: String
            switch st.directional {
            case "d": directional = "directional by day"
            case "n": directional = "directional at night"
            case "dn": directional = "directional"
            default: directional = ""
            }
            let facts = [
                st.power, st.kind,
                st.haatM > 0 ? "HAAT \(st.haatM) m" : "",
                directional,
                st.hd ? "HD" : "",
            ].filter { !$0.isEmpty }.joined(separator: ", ")
            return [Row(name: "Station", value: "\(st.call) · \(st.place)" + (facts.isEmpty ? "" : "\n\(facts)"))]
        }
        // Not licensed here. Only for a call worked out from the RDS code (always real call
        // letters) - an HD NAME that isn't licensed here may be just a name ("WAVE").
        for name in fromRds {
            guard let st = Stations.elsewhere(freqHz, name) else { continue }
            return [Row(name: "Station", value: "\(st.call) · \(st.place)\nlicensed on \(bandText(st.freqHz)) - relayed here")]
        }
        // Build 10: a call that ONLY the US formula gives - not licensed on this frequency, not
        // named in the station's own text. Said as what it is: XHITZ-FM MX (90.3) sends
        // 692B, which spells "WHTZ" - a station in New Jersey. Never the title, never "relayed".
        if !s.rdsCallMaybe.isEmpty {
            let st = Stations.elsewhere(freqHz, s.rdsCallMaybe)
            let whereText = st.map { "which is licensed on \(bandText($0.freqHz)) (\($0.place))" }
                ?? "which is not in the station list"
            return [Row(name: "Station", value: "unconfirmed: the RDS code spells \(s.rdsCallMaybe),\n\(whereText)")]
        }
        return []
    }

    /// FmBand.bandText (9c): the frequency with its band: "101.1 FM" / "1260 AM".
    static func bandText(_ hz: Int) -> String {
        Stations.isAm(hz) ? "\(hz / 1000) AM" : mhzText(hz) + " FM"
    }

    /// FmBand.mhzText (9i): a frequency as text, in MHz: 101_100_000 -> "101.1", and two
    /// decimals only when needed: 87_750_000 -> "87.75".
    static func mhzText(_ hz: Int) -> String {
        hz % 100_000 == 0 ? f("%.1f", Double(hz) / 1_000_000.0) : f("%.2f", Double(hz) / 1_000_000.0)
    }

    /// P3 line (dev builds, 2026-12-11): on AM the MER row shows the primary carriers, measured by
    /// our nrsc5 over the last ~15 s (AM sends no MER of its own). The release keeps its old text.
    static func amMer(_ s: Signal) -> String {
        #if HIDEF_DEV
        if s.amWinFrames > 0 && s.amMerLower > -98 && s.amMerUpper > -98 {
            return f("lower %.1f dB, upper %.1f dB", s.amMerLower, s.amMerUpper)
        }
        #endif
        return "- (AM sends none; see BER)"
    }

    /// P3 line (dev builds, 2026-12-11): AM HD's enhanced layer (P3), only on a station that sends
    /// it, over the last ~15 s: PDU headers fixed / all, audio packets with a good CRC, and the MER
    /// of the secondary and tertiary carriers that carry it. "-" right after a sync loss.
    static func p3Row(_ s: Signal) -> [Row] {
        #if HIDEF_DEV
        if !s.am || s.p3Frames == 0 { return [] }
        if s.amWinFrames == 0 { return [Row(name: "P3", value: "-")] }
        let audio = s.p3Pkt > 0 ? "\(Int((100.0 * Double(s.p3PktOk) / Double(s.p3Pkt)).rounded())) %" : "-"
        return [Row(name: "P3", value: "headers \(s.p3HdrOk)/\(s.p3Hdr), audio \(audio)\n" +
                                      f("MER secondary %.1f dB, tertiary %.1f dB", s.p3MerS, s.p3MerT))]
        #else
        return []
        #endif
    }

    /// M11: the analog FM demodulator's numbers.
    static func analogRow(_ s: Signal) -> [Row] {
        if !s.demodOn { return [Row(name: "Analog", value: "off (Digital only)")] }
        if s.am { return analogAmRow(s) }
        let quiet = s.fmQuietDb <= -98 ? "quieting measuring…" : f("quieting %.1f dB", -s.fmQuietDb)
        let carrier = s.fmCarrierDb <= -98 ? "\(quiet), carrier measuring…" : quiet + f(", carrier %.1f dB", s.fmCarrierDb)
        let stereo: String
        if s.fmStereoMode == "mono" { stereo = "mono (always mono)" }
        else if !s.fmPilot { stereo = "mono (no pilot)" }
        else if s.fmStereoPct == 0 { stereo = f("mono (blended - noisy), pilot %.1f %%", s.fmPilotPct) }
        else { stereo = "stereo \(s.fmStereoPct) %" + f(", pilot %.1f %%", s.fmPilotPct) }
        return [Row(name: "Analog", value: "\(carrier), offset \(s.fmOffsetHz) Hz\n\(stereo)\n" +
                                           "demod \(s.fmLoadPct) % CPU, HD decode \(hdDecode(s))" + cpuLine(s))]
    }

    /// Build 19: the analog AM demodulator's numbers.
    static func analogAmRow(_ s: Signal) -> [Row] {
        let first: String
        if !s.amLocked && s.tunedMs < amAcquireMs { first = "looking for the carrier…" }
        else if !s.amLocked { first = "no carrier" + (s.amCarrierDb > -98 ? f(" (level %.1f dBFS)", s.amCarrierDb) : "") }
        else {
            first = (s.amSnrDb <= -98 ? "C/N measuring…" : f("C/N %.1f dB", s.amSnrDb)) +
                    (s.amCarrierDb > -98 ? f(", carrier %.1f dBFS", s.amCarrierDb) : "") +
                    f(", offset %.0f Hz", s.amOffsetHz)
        }
        let stereo: String
        if s.fmStereoMode == "mono" { stereo = "mono (always mono)" }
        else if s.hdOn && s.synced { stereo = "mono (C-QUAM is off while the HD is in sync)" }
        else if !s.amPilot { stereo = "mono (no C-QUAM pilot)" }
        else if s.amStereoPct == 0 { stereo = f("mono (blended - noisy), pilot %.1f %%", s.amPilotPct) }
        else { stereo = "C-QUAM stereo \(s.amStereoPct) %" + f(", pilot %.1f %%", s.amPilotPct) }
        let bw = f(", audio %.0f kHz", Float(s.amBandwidth) / 1000) +
                 (s.amDeemph ? ", NRSC de-emphasis" : ", flat (no de-emphasis)")
        return [Row(name: "Analog", value: "\(first)\n\(stereo)\(bw)\n" +
                                           "demod \(s.fmLoadPct) % CPU, HD decode \(hdDecode(s))" + cpuLine(s))]
    }

    private static func hdDecode(_ s: Signal) -> String {
        !s.hdOn ? "off" : s.hdSearch == "rest" ? "resting" : "\(s.hdLoadPct) %"
    }

    /// Build 12: where the engine's thread ran - "" when the system doesn't say (the Mac doesn't).
    static func cpuLine(_ s: Signal) -> String {
        if s.cpuCore < 0 || s.cpuMhz <= 0 { return "" }
        let top = s.cpuMaxMhz > 0 ? f(" (fastest core: %.2f GHz)", Float(s.cpuMaxMhz) / 1000) : ""
        return "\non core \(s.cpuCore) at " + f("%.2f GHz", Float(s.cpuMhz) / 1000) + top
    }

    /// M12: what the analog station sends over RDS.
    static func rdsRow(_ s: Signal, rbds: Bool) -> [Row] {
        if s.am || !s.demodOn { return [] }
        if s.rdsPi.isEmpty { return [Row(name: "RDS", value: s.rdsSync ? "found, identifying…" : "none (yet)")] }
        let who = s.rdsCall.isEmpty ? "PI \(s.rdsPi)" : "\(s.rdsCall) (PI \(s.rdsPi))"
        let type = ptyName(s.rdsPty, rbds: rbds)
        var lines = [who + (type.isEmpty ? "" : ", \(type)") + (s.rdsSync ? ", errors \(s.rdsBler) %" : ", lost")]
        if !s.rdsPs.isEmpty {
            lines.append("PS \"\(s.rdsPs)\"" + (s.rdsPsChanges >= Signal.PS_SCROLLING_CHANGES ? " (scrolling)" : ""))
        }
        if !s.rdsPsText.isEmpty { lines.append("PS scrolls: \(s.rdsPsText)") }
        if !s.rdsTitle.isEmpty { lines.append("♪ " + [s.rdsTitle, s.rdsArtist].filter { !$0.isEmpty }.joined(separator: " – ")) }
        if !s.rdsRt.isEmpty { lines.append(s.rdsRt) }
        return [Row(name: "RDS", value: lines.joined(separator: "\n"))]
    }

    /// 11d: what the blend (Auto) is doing.
    static func blendRow(_ s: Signal) -> [Row] {
        if !s.auto { return [] }
        let what: String
        switch s.blendState {
        case "sub": what = "sub-channel plays live (no analog to blend with)"
        case "alone":
            if s.blendSilent { what = "waiting for the HD (silence) \(s.blendSilentSecs) s" }
            else if s.ownAnalogBack {
                what = "HD alone for \(s.blendSinceSecs) s - another station was heard here less than a minute ago (silence in dropouts)"
            } else {
                what = "HD alone for \(s.blendSinceSecs) s - the analog here is another station (silence in dropouts)"
            }
        case "hd": what = "HD" + (s.blendAligned ? "" : " (unaligned)") + " for \(s.blendSinceSecs) s"
        case "toHd": what = "fading to HD"
        case "toAnalog": what = "fading to analog"
        default: what = "analog" + (s.blendMismatch ? " - the HD is another station's" : "")
        }
        let level = s.blendMatchDb != 0 ? f(", analog %+.1f dB", s.blendMatchDb) : ""
        let history = s.blendToHd == 0 ? "" :
            "\nto HD \(s.blendToHd)×, to analog \(s.blendToAnalog)×" +
            (s.blendDips > 0 ? ", quick dips \(s.blendDips)×" : "") +
            (s.blendSilences > 0 ? ", to silence \(s.blendSilences)×" : "") + ", HD \(s.blendHdSecs) s in all" +
            (s.blendReason.isEmpty ? "" : ", last: \(s.blendReason)")
        return [Row(name: "Blend", value: what + level + history)]
    }

    /// 11c: how far the analog lags the HD1 audio, whose station this is, and the dongle's clock.
    static func alignRow(_ s: Signal) -> [Row] {
        let text: String
        if !s.demodOn { text = "off (Digital only)" }
        else if s.alignState == "waiting" { text = "waiting for HD audio" }
        else if s.alignState == "nomatch" { text = f("no match (r %.2f, ", s.alignLastCorr) + "\(s.alignTries) tries)" }
        else if s.alignCount == 0 { text = "measuring…" }
        else {
            let lag = s.alignMs >= 0 ? f("analog lags HD1 by %.1f ms", s.alignMs) : f("analog is %.1f ms AHEAD of HD1", -s.alignMs)
            let sure = s.alignState == "ok" ? "" : " (unconfirmed)"
            let jumps = s.alignJumps > 0 ? ", changed \(s.alignJumps)×" : ""
            // 1.5.1: a station whose HD is its analog upside down - a negative r, and said so.
            let r = s.alignInverted ? -s.alignCorr : s.alignCorr
            let flipped = s.alignInverted ? ", HD polarity flipped" : ""
            text = lag + f(" (r %.2f", r) + flipped + f("), analog %+.1f dB", s.alignGainDb) + sure +
                   "\n\(s.alignCount) measurement\(s.alignCount == 1 ? "" : "s") of \(s.alignTries)\(jumps)"
        }
        // M12 step 2: RDS against the HD's call sign.
        let call = !s.hdSameCall.isEmpty ? s.hdSameCall : !s.rdsPi.isEmpty ? "PI \(s.rdsPi)" : "RDS"
        // Build 10: an RDS code that is not the HD station's own.
        let hdName = !s.hdOtherName.isEmpty ? s.hdOtherName : !s.station.isEmpty ? s.station : "the HD station"
        let ownCode = s.hdOwnPi.isEmpty ? "" : " (\(s.hdOwnPi))"
        let foreignCode: String? = !s.rdsPi.isEmpty && s.rdsPi.lowercased() != s.hdOwnPi.lowercased() ? s.rdsPi : nil
        let same: String
        if s.ownAnalogBack {
            same = "\ntwo stations share this frequency - the analog is \(hdName)'s own again\(ownCode);" +
                   " the HD plays alone until the other station has been gone for a minute"
        } else if s.hdContest == Signal.HD_CONTEST_CONFIRMED {
            same = "\nthe analog here is " + (s.hdSameCall.isEmpty ? "another station" : s.hdSameCall) +
                   (foreignCode.map { " (RDS code \($0))" } ?? "") + " - not \(hdName)\(ownCode)"
        } else if s.hdContest == Signal.HD_CONTEST_SUSPECTED && s.hdSame != Signal.HD_SAME_NO {
            same = (foreignCode.map { "\nRDS code \($0) is not \(hdName)'s\(ownCode)" }
                    ?? "\nanother RDS code than \(hdName)'s\(ownCode) was received") + " - checking the audio…"
        } else if s.analogProgram && s.hdSame != Signal.HD_SAME_NO {   // 1.5.2: found by the audio alone (mismatch.hpp)
            same = "\nthe analog here is another station - its audio is nothing like \(hdName)'s"
        } else if s.hdSame == Signal.HD_SAME_YES {
            same = "\nsame station (RDS \(call) = HD \(s.station))"
        } else if s.hdSame == Signal.HD_SAME_NO {
            switch s.alignState {
            case "ok": same = "\nRDS says \(call), HD says \(s.hdOtherName) - but the audio matches"
            case "nomatch": same = "\nHD = \(s.hdOtherName), another station than \(call) (RDS)"
            default: same = "\nRDS says \(call), HD says \(s.hdOtherName) - checking the audio…"
            }
        } else {
            same = ""
        }
        // Build 6: the dongle's clock against the station's ("corrected" only in Auto).
        let corrected = s.auto ? " - corrected" : ""
        let clock: String
        if s.am || !s.demodOn { clock = "" }
        else if s.clockState == "measured" { clock = f("\ndongle clock %+.1f ppm (measured)", s.clockPpm) + corrected }
        else if s.clockState == "guess" { clock = f("\ndongle clock about %+.0f ppm (from the tuning offset)", s.clockPpm) + corrected }
        else { clock = "" }
        // Build 8: the two ways of measuring the clock disagree, and one was not believed.
        let unused: String
        if clock.isEmpty { unused = "" }
        else if s.clockUnused == "audio" { unused = f("\naudio measurement %+.0f ppm not used: too far from the tuning offset", s.clockUnusedPpm) }
        else if s.clockUnused == "tuning" { unused = f("\ntuning offset %+.0f ppm not used: the audio measurements disagree", s.clockUnusedPpm) }
        else { unused = "" }
        return [Row(name: "Alignment", value: text + same + clock + unused)]
    }

    /// M10c: what the gain watchdog did on this station (auto gain only) - since build 46 from
    /// the engine's answer (GainWatch), as on Android.
    static func watchdogRow(_ s: Signal, _ watch: GainWatch?, nowMs: Int64) -> [Row] {
        guard let w = watch, s.gainAuto, s.gainDb >= 0 else { return [] }
        let changes: String
        if w.lastToTenths < 0 {
            changes = "no changes"
        } else {
            let arrow = w.lastToTenths < w.lastFromTenths ? "↓" : "↑"
            let ago = (nowMs - w.lastAtMs) / 1000
            let agoText = ago < 120 ? "\(ago) s ago" : "\(ago / 60) min ago"
            changes = "↓\(w.downs) ↑\(w.ups) · last \(arrow) " +
                      f("%.1f → %.1f dB", Double(w.lastFromTenths) / 10, Double(w.lastToTenths) / 10) + ", \(agoText)"
        }
        let tries: String
        if w.walking { tries = f("no HD sync - trying %.1f dB…", Double(w.tryingToTenths) / 10) }
        else if w.berTrying { tries = f("high BER - trying %.1f dB…", Double(w.tryingToTenths) / 10) }
        else if w.tryingToTenths >= 0 { tries = f("trying %.1f dB…", Double(w.tryingToTenths) / 10) }
        else if s.am { tries = "BER tries \(w.tries), kept \(w.kept)" }
        else { tries = "MER tries \(w.tries), kept \(w.kept)" }
        return [Row(name: "Watchdog", value: "\(changes)\n\(tries)")]
    }

    // ================================= RDS program types (Rds.kt) =================================

    // North America - RBDS (NRSC-4-B, annex F)
    private static let rbdsNames = [
        "", "News", "Information", "Sports", "Talk", "Rock", "Classic rock", "Adult hits",
        "Soft rock", "Top 40", "Country", "Oldies", "Soft", "Nostalgia", "Jazz", "Classical",
        "Rhythm and blues", "Soft R&B", "Foreign language", "Religious music", "Religious talk",
        "Personality", "Public", "College", "Spanish talk", "Spanish music", "Hip hop", "", "",
        "Weather", "Emergency test", "Emergency",
    ]

    // Everywhere else - RDS (IEC 62106)
    private static let rdsNames = [
        "", "News", "Current affairs", "Information", "Sport", "Education", "Drama", "Culture",
        "Science", "Varied", "Pop music", "Rock music", "Easy listening", "Light classical",
        "Serious classical", "Other music", "Weather", "Finance", "Children's programmes",
        "Social affairs", "Religion", "Phone-in", "Travel", "Leisure", "Jazz music",
        "Country music", "National music", "Oldies music", "Folk music", "Documentary",
        "Alarm test", "Alarm",
    ]

    /// 20, RBDS -> "Religious talk"; 0, unknown or unassigned -> "".
    static func ptyName(_ pty: Int, rbds: Bool) -> String {
        let names = rbds ? rbdsNames : rdsNames
        return names.indices.contains(pty) ? names[pty] : ""
    }
}

/// The signal line under the song, with its coloured ● (MainActivity.updateSignal()).
enum SignalLine {
    /// The dot's colour (R.color.signal_off / good / holding / lost).
    enum Tone: Sendable { case off, good, holding, lost }

    private static func f(_ format: String, _ args: CVarArg...) -> String {
        String(format: format, arguments: args)
    }

    static func make(running: Bool, s: Signal, weak: String?) -> (tone: Tone, text: String) {
        let (tone, text) = line(running: running, s: s, weak: weak)
        // 9e step 3: too much gain -> a warning sign on the line too.
        return (tone, running && Details.overloaded(s) ? "\(text)  ⚠" : text)
    }

    private static func line(running: Bool, s: Signal, weak: String?) -> (Tone, String) {
        if !running { return (.off, "Radio off") }
        if s.isNone { return (.off, "Tuning…") }                // build 50: no reading yet
        // 11d: Auto, in the middle of a crossfade. Towards analog = something wrong ahead in the HD.
        if s.auto && s.blendState == "toHd" { return (.good, "blending → HD") }
        if s.auto && s.blendState == "toAnalog" { return (.holding, "blending → analog  (\(s.blendReason))") }
        // Build 10: the HD stands alone and has dropped out: silence - say so.
        if s.auto && s.blendAlone && s.blendSilent { return (.lost, "HD dropout - silence (\(s.blendSilentSecs) s)") }
        // M11: analog - the dot shows the analog signal; the HD state follows in brackets.
        if s.analog { return analogLine(s) }
        if !s.everSynced { return (.off, "Searching for HD… " + f("%.1f s", Double(s.tunedMs) / 1000)) }
        if !s.synced { return (.lost, "HD signal lost") }
        // M10c step 3: weak -> amber and the word "weak". 9c: AM sends no MER - BER only.
        let tone: Tone = s.holding || weak != nil ? .holding : .good
        let weakWord = weak != nil ? "weak  " : ""
        if s.am { return (tone, "HD \(s.mode)  \(weakWord)BER \(Signal.percent(s.ber))") }
        return (tone, "HD \(s.mode)  \(weakWord)" + f("MER %.1f / %.1f", s.merLower, s.merUpper) + "  BER \(Signal.percent(s.ber))")
    }

    /// M11 / 9k: analog FM - judged by the quieting (a 5-bar S-meter), the HD state in brackets.
    static func analogLine(_ s: Signal) -> (Tone, String) {
        if s.am { return analogAmLine(s) }
        let measuring = s.fmQuietDb <= -98
        let hd = hdInBrackets(s)
        let quiet = -s.fmQuietDb                                       // positive, higher = cleaner
        let bars = Details.quietBarsDb.filter { quiet >= $0 }.count
        let meter = String(repeating: "▮", count: bars) + String(repeating: "▯", count: Details.quietBarsDb.count - bars)
        // 11b: "ST" once at least half the stereo plays; M12: "RDS" once identified and flowing.
        let st = (s.fmStereoPct >= 50 ? " ST" : "") + (!s.rdsPi.isEmpty && s.rdsSync ? " RDS" : "")
        let level = measuring ? "…" : quiet < Details.quietNoiseDb ? "\(meter) noise"
                  : quiet < Details.quietWeakDb ? "\(meter) weak\(st)" : "\(meter)\(st)"
        // An overloaded dongle can look like a strong, silent station -> never green then.
        let overload = s.peakDbfs > Details.overloadDbfs
        let tone: Tone = measuring ? .off : quiet < Details.quietNoiseDb ? .lost
                       : quiet < Details.quietWeakDb || overload ? .holding : .good
        return (tone, "Analog FM  \(level)  (\(hd))")
    }

    /// Build 19: analog AM - the carrier-to-noise as the bars, "no carrier" on a dead channel.
    static func analogAmLine(_ s: Signal) -> (Tone, String) {
        let hd = hdInBrackets(s)
        if !s.amLocked && s.tunedMs < Details.amAcquireMs { return (.off, "Analog AM  …  (\(hd))") }
        if !s.amLocked { return (.lost, "Analog AM  no carrier  (\(hd))") }
        let measuring = s.amSnrDb <= -98
        let cn = s.amSnrDb
        let bars = Details.amBarsDb.filter { cn >= $0 }.count
        let meter = String(repeating: "▮", count: bars) + String(repeating: "▯", count: Details.amBarsDb.count - bars)
        let st = s.amStereoPct >= 50 ? " ST" : ""
        let level = measuring ? "…" : cn < Details.amNoiseDb ? "\(meter) noise"
                  : cn < Details.amWeakDb ? "\(meter) weak\(st)" : "\(meter)\(st)"
        let overload = Details.overloaded(s)                           // build 42: AM's own limit
        let tone: Tone = measuring ? .off : cn < Details.amNoiseDb ? .lost
                       : cn < Details.amWeakDb || overload ? .holding : .good
        return (tone, "Analog AM  \(level)  (\(hd))")
    }

    /// The HD state in brackets after an analog line.
    static func hdInBrackets(_ s: Signal) -> String {
        if !s.hdOn { return "HD off" }                                  // Analog only
        if !s.everSynced { return s.hdResting ? "no HD" : "no HD yet" }
        if !s.synced { return "HD lost" }
        if s.blendMismatch { return "HD ≠ analog" }
        if s.am { return "HD \(s.mode) BER \(Signal.percent(s.ber))" }
        return "HD \(s.mode) " + f("MER %.1f / %.1f", s.merLower, s.merUpper)
    }
}

/// Build 67: the "other station's HD" notice under the signal line - MainActivity's M12 step 2
/// (updateSignal, binding.otherHdNotice; strings.xml other_hd_listen / other_analog_listen /
/// other_analog_listen_unnamed, build 13's two_stations_tap_hd / _analog). A frequency is not a
/// station: with a distant station coming in over a local one, the HD can be one station's and the
/// analog another's - the engine says so (Signal.otherHd: the analog's RDS code against the HD's
/// call sign, confirmed by the audio). Android's line ends "- tap to listen"; on the Mac the
/// action is a button of its own (RadioView), which says what a click does.
struct OtherStationNotice: Equatable {
    /// "The HD here is KSOF (another station)."
    let text: String
    /// "Listen to the HD" / "Listen to the Analog" (Radio.listenToOtherStation plays the other one).
    let button: String

    /// nil = no notice (the radio off, or the HD and the analog are one station's). 1.5.2: nor in
    /// Auto - there the analog's own button says it (RadioView.programButtons). Except while the HD
    /// stands alone and hasn't held for one whole second yet: no button then, only silence.
    static func make(running: Bool, s: Signal) -> OtherStationNotice? {
        guard running && s.otherHd && !s.analogProgram && (!s.auto || s.blendAlone) else { return nil }
        let hdName = s.hdOtherName.isEmpty ? s.station : s.hdOtherName
        // Build 13: the analog is the HD station's own again, but the other station was heard less
        // than a minute ago - "another station" would contradict the RDS row.
        if s.ownAnalogBack {
            let hd = hdName.isEmpty ? "Listen to the HD" : "Listen to the HD (\(hdName))"
            return OtherStationNotice(text: "Two stations share this frequency.",
                                      button: s.analog ? hd : "Listen to the Analog")
        }
        // Hearing the analog: the HD is the other station's.
        if s.analog {
            return OtherStationNotice(text: hdName.isEmpty ? "The HD here is another station's."
                                                           : "The HD here is \(hdName) (another station).",
                                      button: "Listen to the HD")
        }
        // Hearing the HD: the analog is the other station's (named by its RDS code, if known).
        return OtherStationNotice(text: s.hdSameCall.isEmpty ? "The analog here is another station."
                                                             : "The analog here is \(s.hdSameCall) (another station).",
                                  button: "Listen to the Analog")
    }
}

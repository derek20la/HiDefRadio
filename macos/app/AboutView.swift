// AboutView.swift - Settings > About's texts and the sheet that shows them (macOS port, build 73):
// the Android app's About section (res/xml/settings.xml, SettingsActivity; 9f, 13b, 14c, build 7).
//
// The GPL asks a program to show its license and that it comes with no warranty, and the
// libraries' licenses travel with the app: the texts are bundled in Contents/Resources/licenses/
// (CMakeLists.txt - Android's own GPL / LGPL files, the DSEG font's license, and the Mac's own
// NOTICES.txt: Android's credits without its Android libraries). What Settings shows:
//   - the version and build;
//   - Getting started (Android's welcome card, build 7 - the Mac's way of doing things);
//   - Free software (GNU GPL v3 or later), no warranty, the license's text;
//   - the source code's address;
//   - the open-source licenses: the notices, GPL v3, GPL v2, LGPL v2.1, the font's OFL (Android
//     also lists Apache 2.0 - for AndroidX, Material and Kotlin, which the Mac doesn't have);
//   - the privacy policy (14c - "collects nothing");
//   - the built-in station list's source and date (13b).

import AppKit
import SwiftUI

/// What an About sheet shows.
enum AboutPage: String, Identifiable {
    case gettingStarted, license, licenses, privacy
    var id: String { rawValue }
}

@MainActor
enum About {
    /// "1.4.2 (build 73)" - the bundle's own numbers (version.properties, through Info.plist).
    static var version: String {
        let info = Bundle.main.infoDictionary
        let short = info?["CFBundleShortVersionString"] as? String ?? "?"
        let build = info?["CFBundleVersion"] as? String ?? "?"
        return "\(short) (build \(build))"
    }

    static let sourceURL = URL(string: "https://github.com/derek20la/HiDefRadio")!     // strings.xml source_url
    static let privacyURL = URL(string: "https://github.com/derek20la/hidefradio-privacy")!   // privacy_url

    /// The open-source licenses, Android's license_names / license_files without Apache 2.0.
    static let licenses: [(name: String, file: String)] = [
        ("Credits and notices", "NOTICES"),
        ("GNU GPL v3 (HiDef Radio, nrsc5)", "GPL-3.0"),
        ("GNU GPL v2 (librtlsdr, FFTW, FAAD2)", "GPL-2.0"),
        ("GNU LGPL v2.1 (libusb)", "LGPL-2.1"),
        ("SIL Open Font License 1.1 (DSEG font)", "DSEG-LICENSE"),
    ]

    /// A bundled license text ("GPL-3.0" -> Contents/Resources/licenses/GPL-3.0.txt).
    static func text(_ file: String) -> String {
        guard let url = Bundle.main.url(forResource: file, withExtension: "txt", subdirectory: "licenses"),
              let text = try? String(contentsOf: url, encoding: .utf8) else {
            return "(\(file).txt is missing from the app.)"
        }
        return text
    }

    /// "FCC, 2026-10-26: 22,916 FM and 4,618 AM stations" - from the first line of the bundled
    /// fm.txt / am.txt ("# HiDef Radio station list - source: FCC FM Query (public domain) - date
    /// 2026-10-26 - stations 22916"; tools/fcc/make_stations.py writes it).
    static var stationList: String {
        func header(_ name: String) -> (date: String, count: Int)? {
            guard let url = Bundle.main.url(forResource: name, withExtension: "txt", subdirectory: "stations"),
                  let handle = try? FileHandle(forReadingFrom: url),
                  let data = try? handle.read(upToCount: 400),
                  let line = String(decoding: data, as: UTF8.self).split(separator: "\n").first else { return nil }
            var date = "", count = 0
            for part in line.components(separatedBy: " - ") {
                if part.hasPrefix("date ") { date = String(part.dropFirst(5)) }
                if part.hasPrefix("stations ") { count = Int(part.dropFirst(9)) ?? 0 }
            }
            return date.isEmpty ? nil : (date, count)
        }
        guard let fm = header("fm") else { return "not found" }
        let am = header("am")
        return "FCC, \(fm.date): \(fm.count.formatted()) FM" + (am.map { " and \($0.count.formatted()) AM" } ?? "") + " stations"
    }

    /// Android's welcome card (strings.xml welcome_text), told the Mac's way.
    static let gettingStarted = """
        1. Plug an RTL-SDR dongle into the Mac and connect an antenna - or use a dongle on another \
        computer through rtl_tcp (Settings > Source).

        2. Click the frequency display, or just start typing, to tune a station: for example 101.1 or \
        550 (⌘L does the same).

        3. ❮ ❯ step through the band, ⌘← ⌘→ through your favorites. The star saves a favorite.

        4. The sound starts in analog. On a station with HD Radio it blends to HD automatically, after \
        about ten seconds on FM and about twenty on AM. A click on the signal line under the station \
        shows the signal details (⌥⌘I).

        5. For checking reception: Radio > Debug Info has a speed test, and Radio > Gain Sweep records \
        the station at Auto and at six fixed gains - IQ files in your recordings folder, each with a \
        .csv of the signal figures (about 540 MB on FM, 775 MB on AM).
        """

    /// Android's about_privacy_text, for the Mac.
    static let privacy = """
        HiDef Radio does not collect, send or share any personal data.

        Your favorites, program names, settings, station logos and remembered tuner gains are kept \
        on this Mac only. Settings' Forget… buttons, or removing the app with its settings, delete them.

        No account, no ads, no tracking.

        The full policy: \(privacyURL.absoluteString)
        """
}

/// One About text in a sheet: the title, the text (selectable, scrolling), and Done. The licenses'
/// sheet has a menu of the five texts above it; the privacy policy a link to its web page.
struct AboutSheet: View {
    let page: AboutPage
    @Environment(\.dismiss) private var dismiss
    @State private var licenseFile = "NOTICES"

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(title).font(.headline)
            if page == .licenses {
                Picker("License", selection: $licenseFile) {
                    ForEach(About.licenses, id: \.file) { Text($0.name).tag($0.file) }
                }
                .labelsHidden()
            }
            // Build 78 (Derek: the first launch's welcome had "so much space on the bottom"): the
            // two short texts - Getting Started, the privacy policy - without the scrolling box,
            // so the sheet is as tall as its text (all sheets were 420 pt or more, ~100 of it
            // empty under the welcome). The long license texts keep it, in their 560-pt sheet.
            if short {
                textBox
                    .fixedSize(horizontal: false, vertical: true)   // the whole text, wrapped
                    .background(Color(nsColor: .textBackgroundColor))
            } else {
                ScrollView { textBox }
                    .background(Color(nsColor: .textBackgroundColor))
            }
            HStack {
                if page == .privacy {
                    Link("Open the Web Page", destination: About.privacyURL)
                }
                Spacer()
                Button("Done") { dismiss() }
                    .keyboardShortcut(.defaultAction)
            }
        }
        .padding(20)
        .frame(width: 600, height: short ? nil : 560)           // build 78: nil = as tall as the text
    }

    /// Build 78: a text short enough to show whole, without scrolling.
    private var short: Bool { page == .gettingStarted || page == .privacy }

    /// The text itself - selectable; the licenses in a fixed-width font, as they were written.
    private var textBox: some View {
        Text(text)
            .font(page == .license || page == .licenses ? .system(size: 11, design: .monospaced) : .body)
            .textSelection(.enabled)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(8)
    }

    private var title: String {
        switch page {
        case .gettingStarted: return "Getting Started"
        case .license: return "HiDef Radio is free software: GNU GPL v3 or later, with ABSOLUTELY NO WARRANTY"
        case .licenses: return "Open-Source Licenses"
        case .privacy: return "Privacy Policy"
        }
    }

    private var text: String {
        switch page {
        case .gettingStarted: return About.gettingStarted
        case .license: return About.text("GPL-3.0")
        case .licenses: return About.text(licenseFile)
        case .privacy: return About.privacy
        }
    }
}

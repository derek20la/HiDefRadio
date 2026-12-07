// make_background.swift - draws the background of the Mac DMG's window (macOS port, the first
// beta's package - build 79; PLAN.md "How build 79 is done").
//
//   swift macos/packaging/make_background.swift <output folder> [<HiDefRadio.app> for previews]
//
// Writes into the output folder:
//   background.png / background@2x.png  the background at 900 x 700 points, 1x and 2x pixels;
//                                       macos/package.sh joins them into one HiDPI TIFF
//                                       (`tiffutil -cathidpicheck`), which Finder shows sharp on
//                                       both kinds of screen
//   preview-light.png / preview-dark.png  (only with the app given) the window's content as a
//                                       tester with Finder's default settings sees it (600 x 490:
//                                       the 520-pt window minus its title bar), with the two icons
//                                       and their names as Finder draws them in Light and in Dark
//                                       Mode - to look at, not packaged
// and prints the contrast of both kinds of icon name against the drawn background.
//
// The drawing (the numbers dmgbuild's settings use too - macos/packaging/dmg_settings.py): 600 x 400
// points at the picture's top left; 128-point icons, the app's centre at (150, 190), Applications'
// at (450, 190), measured from the top left. The picture itself is 900 x 700 (build 80): the window
// is 600 x 520 so that the drawing shows whole even under all of Finder's bars (build 79's 600 x 400
// cut the hint off - Derek's test), which leaves ~90 pt below the drawing with Finder's defaults,
// and a window enlarged by hand grows further - the picture's gradient carries on there, where
// Finder would otherwise show white. Between them an arrow in the VFD's colour (#73F2D9, RadioView.swift's
// vfdOn); above, "Drag HiDef Radio to Applications"; at the bottom the first-open hint for an app
// without a Developer ID (Derek's decision for the beta): "Open Anyway" in Privacy & Security - on
// macOS 14 as on 15 and later, so one hint fits every Mac the app runs on.
//
// Why a mid-tone background: Finder draws the icons' names itself, near-black in Light Mode and
// white in Dark Mode, whatever the picture behind them - a light background loses the white names,
// a dark one the black names. Where the names sit, the background's relative luminance is kept near
// 0.18, the point where black and white text contrast with it about equally (~4:1 each, the label
// colours being 85 % opaque). The check below measures it on the drawn pixels and fails below 3:1.
import AppKit

let args = CommandLine.arguments
guard args.count == 2 || args.count == 3 else {
    FileHandle.standardError.write("usage: make_background.swift <output folder> [<HiDefRadio.app>]\n".data(using: .utf8)!)
    exit(2)
}
let outDir = URL(fileURLWithPath: args[1], isDirectory: true)
let appPath: String? = args.count == 3 ? args[2] : nil
try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

// ---- The geometry, in points from the top left (as Finder and dmgbuild count). ----
let W: CGFloat = 600, H: CGFloat = 400                 // the drawing
let canvasW: CGFloat = 900, canvasH: CGFloat = 700     // the whole picture (the gradient carries on)
let previewW: CGFloat = 600, previewH: CGFloat = 490   // the window's content with Finder's defaults
let iconSize: CGFloat = 128
let appCentre = CGPoint(x: 150, y: 190)
let applicationsCentre = CGPoint(x: 450, y: 190)
let labelY: CGFloat = 270            // the middle of the names' line under the icons (checked below)

// AppKit draws from the bottom left; every position here is given from the top left, as above -
// so it needs the height of the bitmap being drawn (the picture, or a preview), set by render().
var bitmapHeight: CGFloat = canvasH
func fromTop(_ y: CGFloat) -> CGFloat { bitmapHeight - y }

// ---- Colours (sRGB). ----
func srgb(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat = 1) -> NSColor {
    NSColor(srgbRed: r, green: g, blue: b, alpha: a)
}
// The background: a dark slate blue-grey at the top, lighter towards the bottom; the names' row
// (y = 270 of 400) falls on a luminance near 0.17. (The first try, 10 % lighter, measured 0.21 there:
// black names 4.6:1 but white ones only 3.4:1 - so darker, for about 4:1 each.)
let topColour = srgb(0.225, 0.288, 0.351)
let bottomColour = srgb(0.36, 0.432, 0.495)
let vfdOn = srgb(0.45, 0.95, 0.85)                 // the VFD's lit colour, #73F2D9
let text = srgb(1, 1, 1)                           // the instructions: white
let hintText = srgb(1, 1, 1, 0.88)                 // the first-open hint: a little quieter

// ---- A bitmap of width x height points at a given scale (1 = a pixel per point, 2 = Retina). ----
// The bitmap's size is set in points, so everything below draws in points and AppKit scales it.
func newBitmap(scale: CGFloat, width: CGFloat, height: CGFloat) -> NSBitmapImageRep {
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil,
                               pixelsWide: Int(width * scale), pixelsHigh: Int(height * scale),
                               bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                               colorSpaceName: .calibratedRGB, bytesPerRow: 0, bitsPerPixel: 0)!
        .retagging(with: .sRGB)!
    rep.size = NSSize(width: width, height: height)
    return rep
}

// Centred text in a box given by its top edge; the box is as wide as the window, minus margins.
func drawCentred(_ string: String, font: NSFont, colour: NSColor, top: CGFloat, height: CGFloat) {
    let style = NSMutableParagraphStyle()
    style.alignment = .center
    let attributed = NSAttributedString(string: string, attributes: [
        .font: font, .foregroundColor: colour, .paragraphStyle: style])
    attributed.draw(in: NSRect(x: 30, y: fromTop(top + height), width: W - 60, height: height))
}

func drawBackground() {
    // The gradient, top to bottom over the drawing's 400 points (angle -90: from the rectangle's
    // top edge down), as wide as the whole picture; below it the gradient's last colour to the
    // picture's bottom - no seam, and the names' row keeps the luminance measured below.
    NSGradient(starting: topColour, ending: bottomColour)!
        .draw(in: NSRect(x: 0, y: fromTop(H), width: canvasW, height: H), angle: -90)
    bottomColour.setFill()
    NSRect(x: 0, y: fromTop(canvasH), width: canvasW, height: canvasH - H).fill()

    // The instruction, above the icons.
    drawCentred("Drag HiDef Radio to Applications",
                font: .systemFont(ofSize: 20, weight: .semibold), colour: text, top: 48, height: 30)

    // The arrow between the icons: a line and an open head, round ends, in the VFD's colour with a
    // faint glow of the same colour (as the VFD panel's glow in the app). From 76 points right of
    // the app's centre to 76 left of Applications' - 12 points clear of both 128-point icons.
    let y = fromTop(appCentre.y)
    let start = appCentre.x + 76, end = applicationsCentre.x - 76
    let arrow = NSBezierPath()
    arrow.move(to: NSPoint(x: start, y: y))
    arrow.line(to: NSPoint(x: end, y: y))
    arrow.move(to: NSPoint(x: end - 18, y: y + 16))
    arrow.line(to: NSPoint(x: end, y: y))
    arrow.line(to: NSPoint(x: end - 18, y: y - 16))
    arrow.lineWidth = 6
    arrow.lineCapStyle = .round
    arrow.lineJoinStyle = .round
    NSGraphicsContext.saveGraphicsState()
    let glow = NSShadow()
    glow.shadowColor = vfdOn.withAlphaComponent(0.55)
    glow.shadowBlurRadius = 8
    glow.shadowOffset = .zero
    glow.set()
    vfdOn.setStroke()
    arrow.stroke()
    NSGraphicsContext.restoreGraphicsState()

    // A thin line above the hint, then the hint itself (two lines).
    srgb(1, 1, 1, 0.18).setFill()
    NSRect(x: 60, y: fromTop(318), width: W - 120, height: 1).fill()
    // Worded for every macOS the app runs on: 15 and later say "could not verify" with a Done
    // button, 14 words its message and buttons otherwise - so "close its message".
    drawCentred("First open: if macOS won't open HiDef Radio, close its message,\n"
                + "then go to System Settings › Privacy & Security › Open Anyway.",
                font: .systemFont(ofSize: 12.5), colour: hintText, top: 330, height: 40)
}

// Renders `draw` into a width x height-point bitmap at `scale` and returns it. (A preview is the
// picture's top-left part: drawn the same, on a smaller bitmap - what lies beyond is cut.)
func render(scale: CGFloat, width: CGFloat = canvasW, height: CGFloat = canvasH,
            _ draw: () -> Void) -> NSBitmapImageRep {
    bitmapHeight = height
    let rep = newBitmap(scale: scale, width: width, height: height)
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
    draw()
    NSGraphicsContext.current?.flushGraphics()
    NSGraphicsContext.restoreGraphicsState()
    return rep
}

func writePNG(_ rep: NSBitmapImageRep, _ name: String) throws {
    try rep.representation(using: .png, properties: [:])!.write(to: outDir.appendingPathComponent(name))
}

let bg1x = render(scale: 1, drawBackground)
let bg2x = render(scale: 2, drawBackground)
try writePNG(bg1x, "background.png")
try writePNG(bg2x, "background@2x.png")

// ---- The names' contrast, measured on the drawn 1x background under each icon. ----
// WCAG's relative luminance and contrast ratio. Finder's names are the system's label colour:
// black at 85 % in Light Mode, white at 85 % in Dark Mode - blended over the background here (in
// sRGB, as the screen does) before measuring.
func linear(_ c: CGFloat) -> CGFloat { c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4) }
func luminance(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat) -> CGFloat {
    0.2126 * linear(r) + 0.7152 * linear(g) + 0.0722 * linear(b)
}
func contrast(_ a: CGFloat, _ b: CGFloat) -> CGFloat { (max(a, b) + 0.05) / (min(a, b) + 0.05) }

var worst: CGFloat = 99
for (name, centre) in [("HiDef Radio", appCentre), ("Applications", applicationsCentre)] {
    // colorAt counts pixels from the top left, as the geometry above does.
    let c = bg1x.colorAt(x: Int(centre.x), y: Int(labelY))!.usingColorSpace(.sRGB)!
    let (r, g, b) = (c.redComponent, c.greenComponent, c.blueComponent)
    let bgL = luminance(r, g, b)
    let blackL = luminance(0.15 * r, 0.15 * g, 0.15 * b)                          // 85 % black over it
    let whiteL = luminance(0.85 + 0.15 * r, 0.85 + 0.15 * g, 0.85 + 0.15 * b)    // 85 % white over it
    let light = contrast(bgL, blackL), dark = contrast(bgL, whiteL)
    worst = min(worst, light, dark)
    print(String(format: "\"%@\": background luminance %.3f - name in Light Mode %.1f:1, in Dark Mode %.1f:1",
                 name, bgL, light, dark))
}
if worst < 3 {
    FileHandle.standardError.write("make_background: an icon name would read worse than 3:1\n".data(using: .utf8)!)
    exit(1)
}

// ---- The previews (only with the app given): the 2x background, the two icons as Finder shows
// them (the app's own icon, the system's Applications folder icon) and their names in each mode's
// label colour, 13 points (dmgbuild's text size). Not exactly Finder's drawing - close enough to
// judge the colours and the spacing.
if let appPath {
    // The app's icon from its own AppIcon.icns (Info.plist's CFBundleIconFile): asked of
    // NSWorkspace, a just-built bundle that Launch Services has not registered yet comes back as a
    // blank document (seen on the first try for build 79). Finder, in the DMG, reads the bundle.
    let icns = URL(fileURLWithPath: appPath).appendingPathComponent("Contents/Resources/AppIcon.icns")
    let appIcon = NSImage(contentsOf: icns) ?? NSWorkspace.shared.icon(forFile: appPath)
    let applicationsIcon = NSWorkspace.shared.icon(forFile: "/Applications")
    for (mode, label) in [("light", srgb(0, 0, 0, 0.85)), ("dark", srgb(1, 1, 1, 0.85))] {
        let rep = render(scale: 2, width: previewW, height: previewH) {
            drawBackground()
            for (icon, name, centre) in [(appIcon, "HiDef Radio", appCentre),
                                         (applicationsIcon, "Applications", applicationsCentre)] {
                icon.draw(in: NSRect(x: centre.x - iconSize / 2, y: fromTop(centre.y + iconSize / 2),
                                     width: iconSize, height: iconSize))
                let style = NSMutableParagraphStyle()
                style.alignment = .center
                NSAttributedString(string: name, attributes: [
                    .font: NSFont.systemFont(ofSize: 13), .foregroundColor: label, .paragraphStyle: style])
                    .draw(in: NSRect(x: centre.x - 80, y: fromTop(labelY + 9), width: 160, height: 18))
            }
        }
        try writePNG(rep, "preview-\(mode).png")
    }
}
print("make_background: written to \(outDir.path)")

#!/usr/bin/env python3
"""make_mac_icon.py - the Mac app's icon, made from the Android app's own (macOS port, build 62).

Derek: "the same as Android". Android's icon is an adaptive icon drawn as two vector drawables
(app/src/main/res/drawable/): ic_launcher_background.xml (one colour, #0C1416) and
ic_launcher_foreground.xml (the seven-segment "Hd" like the VFD: unlit segments, two glow strokes,
the lit segments, the underline). This script turns them into an Icon Composer document,
macos/app/AppIcon.icon - Apple's icon format since macOS 26 ("Liquid Glass": the glass edge, and
the dark and tinted looks that follow System Settings > Appearance):

    AppIcon.icon/icon.json        the background colour, one group with one layer, its settings
    AppIcon.icon/Assets/hd.svg    the foreground, as an SVG

The build (macos/CMakeLists.txt) compiles it with Xcode's actool into Assets.car (macOS 26 and
later) AND AppIcon.icns - actool's own flat copy for macOS 14 and 15, which can't read the new
format. One source, both formats.

Framing: an Android launcher shows the middle 72 x 72 of the 108 x 108 drawing, inside its shape.
Icon Composer's artwork is full-bleed (1024 x 1024; the system cuts the shape), so the SVG's
viewBox is that middle square, 18 ... 90 - the "Hd" fills the Mac's icon as it fills Android's.

The vector drawables' pathData is SVG path syntax already; their attributes map one to one
(fillColor/fillAlpha -> fill/fill-opacity, strokeColor/strokeAlpha/strokeWidth/strokeLineJoin ->
stroke/stroke-opacity/stroke-width/stroke-linejoin; a path without a fillColor isn't filled).

Run it again (from anywhere) only when Android's icon changes, and commit what it writes:
    python3 -I tools/icon/make_mac_icon.py
The result can also be opened and adjusted in Icon Composer (Xcode > Open Developer Tool).
"""
import json
import os
import re

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DRAWABLES = os.path.join(REPO, "app", "src", "main", "res", "drawable")
OUT = os.path.join(REPO, "macos", "app", "AppIcon.icon")


def paths(name):
    """Each <path> of a vector drawable, as a dict of its android: attributes."""
    with open(os.path.join(DRAWABLES, name), encoding="utf-8") as f:
        xml = f.read()
    return [dict(re.findall(r'android:(\w+)="([^"]*)"', block)) for block in xml.split("<path")[1:]]


def svg_path(a):
    """One vector-drawable path as an SVG <path>."""
    attrs = ['d="%s"' % a["pathData"]]
    if "fillColor" in a:
        attrs.append('fill="%s" fill-opacity="%s"' % (a["fillColor"], a.get("fillAlpha", "1")))
    else:
        attrs.append('fill="none"')
    if "strokeColor" in a:
        attrs.append('stroke="%s" stroke-opacity="%s" stroke-width="%s" stroke-linejoin="%s"'
                     % (a["strokeColor"], a.get("strokeAlpha", "1"), a["strokeWidth"],
                        a.get("strokeLineJoin", "miter")))
    return "  <path " + " ".join(attrs) + "/>"


def srgb(hex_colour):
    """"#0C1416" -> Icon Composer's "srgb:0.04706,0.07843,0.08627,1.00000"."""
    v = int(hex_colour.lstrip("#"), 16)
    r, g, b = (v >> 16) & 255, (v >> 8) & 255, v & 255
    return "srgb:%.5f,%.5f,%.5f,1.00000" % (r / 255, g / 255, b / 255)


def main():
    background = paths("ic_launcher_background.xml")[0]["fillColor"]
    svg = ['<?xml version="1.0" encoding="UTF-8"?>',
           "<!-- HiDef Radio's icon: Android's ic_launcher_foreground.xml (seven-segment \"Hd\" like the",
           "     VFD), its middle 72 x 72 on Icon Composer's 1024 canvas. Made by",
           "     tools/icon/make_mac_icon.py - change Android's drawing and run that, not this. -->",
           '<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="18 18 72 72">']
    svg += [svg_path(a) for a in paths("ic_launcher_foreground.xml")]
    svg.append("</svg>")

    # Icon Composer's document: the background as the icon's fill; the "Hd" as one layer in one
    # group - with the system's neutral shadow, and no translucency (the glow and the unlit
    # segments are drawn into the layer itself, as on Android).
    icon = {
        "fill": {"solid": srgb(background)},
        "groups": [{
            "layers": [{"image-name": "hd.svg", "name": "hd"}],
            "shadow": {"kind": "neutral", "opacity": 0.5},
            "translucency": {"enabled": False, "value": 0.5},
        }],
        "supported-platforms": {"squares": "shared"},
    }

    os.makedirs(os.path.join(OUT, "Assets"), exist_ok=True)
    with open(os.path.join(OUT, "Assets", "hd.svg"), "w", encoding="utf-8") as f:
        f.write("\n".join(svg) + "\n")
    with open(os.path.join(OUT, "icon.json"), "w", encoding="utf-8") as f:
        json.dump(icon, f, indent=2)
        f.write("\n")
    print("wrote", os.path.relpath(OUT, REPO), "- background", background)


if __name__ == "__main__":
    main()

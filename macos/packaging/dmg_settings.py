# dmg_settings.py - dmgbuild's settings for the Mac DMG (macOS port, the first beta's package -
# build 79; PLAN.md "How build 79 is done"). dmgbuild runs this file and reads the names it sets.
#
# macos/package.sh calls dmgbuild with it:
#   dmgbuild -s macos/packaging/dmg_settings.py -D app=<universal HiDefRadio.app>
#            -D background=<background.tiff> "<volume name>" <output .dmg>
# The two -D values come in as `defines` (dmgbuild gives this file that dictionary); the volume
# name ("HiDef Radio 1.4.2 beta 1") and the file name come from package.sh, which reads the version
# from the app's Info.plist.
#
# The window's numbers are make_background.swift's (the picture is drawn for them): the drawing
# 600 x 400 points, 128-point icons, the app's centre at (150, 190), Applications' at (450, 190),
# from the top left of the window's content. Change them in both files together.
import os.path

app = defines["app"]                    # noqa: F821 - `defines` is dmgbuild's
app_name = os.path.basename(app)        # "HiDef Radio.app" - package.sh's name for it (Finder
                                        # shows an app by its file name: "HiDef Radio")

# ---- What the DMG holds ----
# The app, and a link to /Applications to drag it onto. dmgbuild also copies the background into
# a hidden .background folder and points the window at it.
files = [app]
symlinks = {"Applications": "/Applications"}

# The volume's own icon (on the desktop and in Finder's sidebar while it is mounted): the app's.
icon = os.path.join(app, "Contents", "Resources", "AppIcon.icns")

# ---- The image ----
# UDZO: read-only, zlib-compressed - opens on every macOS. HFS+ (dmgbuild's default): the file
# system every DMG tool and macOS version handles. The size: dmgbuild measures the files and adds
# room for the file system.
format = "UDZO"
filesystem = "HFS+"
size = None

# ---- The window ----
background = defines["background"]      # noqa: F821 - the HiDPI TIFF (1x + 2x)
# Where the window opens on the screen and how big. This is Finder's whole window frame - the title
# bar and whatever bars Finder shows are inside it, not added to it. Build 79 had 600 x 400 (the
# drawing's size) and cut the first-open hint off (Derek's test, 2026-12-07): his Finder showed the
# title bar (~30 pt), the tab bar (~30), the path bar (~28) and the status bar (~28) - ~116 pt in
# all, and the "show_..." settings below cannot hide the last three (they are Finder-wide View
# settings on current macOS). So 520 high: with every bar the whole 400-pt drawing shows; with
# Finder's defaults (the title bar only) ~90 pt of the background's continuation show below it
# (make_background.swift draws the picture 900 x 700, the drawing in its top-left 600 x 400).
window_rect = ((200, 120), (600, 520))
default_view = "icon-view"
# A plain window: no toolbar, sidebar, path bar, status bar or tabs - only the picture and the two
# icons.
show_status_bar = False
show_tab_view = False
show_toolbar = False
show_pathbar = False
show_sidebar = False
# Icons and their names: 128 points (the picture's spacing is drawn for it), names under the
# icons, 13 points (as the previews).
icon_size = 128
text_size = 13
label_pos = "bottom"
arrange_by = None                       # free positions - the two below
icon_locations = {
    app_name: (150, 190),
    "Applications": (450, 190),
}

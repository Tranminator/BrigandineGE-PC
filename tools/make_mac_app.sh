#!/bin/bash
# Builds Brigandine.app: double-click to play on macOS.
#
#   tools/make_mac_app.sh [build dir] [disc folder] [app path]
#   defaults:            build/cmake  iso          ~/Applications/Brigandine.app
#
# The app holds its own copy of the game executable, fonts and SDL libraries, so rebuilding the
# project does not touch it: run this script again to update it. The disc images stay where they
# are; the app remembers the disc folder (Disc 1/ and Disc 2/ inside it, the first .bin of each).
# Saves, states, settings and the logs of the last two runs (last-run.log, previous-run.log) are
# in ~/Library/Application Support/PortGamePC/Brigandine, the same folder as a terminal run.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$(cd "${1:-$ROOT/build/cmake}" && pwd)"
ISO="$(cd "${2:-$ROOT/iso}" && pwd)"
APP="${3:-$HOME/Applications/Brigandine.app}"
[[ "$APP" == *.app ]] || { echo "the app path must end in .app: $APP" >&2; exit 1; }

EXE="$BUILD/brigandine"
[ -x "$EXE" ] || { echo "no executable at $EXE: build the project first (./build.sh)" >&2; exit 1; }
ls "$ISO/Disc 1/"*.bin >/dev/null 2>&1 || { echo "no Disc 1 image in $ISO/Disc 1/" >&2; exit 1; }

# the SDL2 library the executable links, and SDL3 behind it when SDL2 is sdl2-compat
SDL2="$(otool -L "$EXE" | awk '/libSDL2/ {print $1; exit}')"
[ -f "$SDL2" ] || { echo "SDL2 library not found ($SDL2)" >&2; exit 1; }
SDL3=""
if strings "$SDL2" | grep -q 'libSDL3.dylib'; then
    for d in "$(dirname "$SDL2")" "$(brew --prefix sdl3 2>/dev/null)/lib" /opt/homebrew/lib /usr/local/lib; do
        [ -f "$d/libSDL3.0.dylib" ] && { SDL3="$d/libSDL3.0.dylib"; break; }
    done
    [ -n "$SDL3" ] || { echo "sdl2-compat needs libSDL3.0.dylib, not found" >&2; exit 1; }
fi

TMP="$(mktemp -d)"
trap 'rm -rf "${TMP:?}"' EXIT
C="$TMP/Brigandine.app/Contents"
mkdir -p "$C/MacOS" "$C/Resources" "$C/Frameworks"

cp "$EXE" "$C/MacOS/brigandine-game"
cp -R "$BUILD/assets" "$C/Resources/assets"      # SDL_GetBasePath() is Contents/Resources in an app
cp "$SDL2" "$C/Frameworks/libSDL2-2.0.0.dylib"
chmod u+w "$C/Frameworks/"*
install_name_tool -id @rpath/libSDL2-2.0.0.dylib "$C/Frameworks/libSDL2-2.0.0.dylib" 2>/dev/null
install_name_tool -change "$SDL2" @executable_path/../Frameworks/libSDL2-2.0.0.dylib "$C/MacOS/brigandine-game" 2>/dev/null
if [ -n "$SDL3" ]; then                         # sdl2-compat loads @loader_path/libSDL3.dylib
    cp "$SDL3" "$C/Frameworks/libSDL3.dylib"
    chmod u+w "$C/Frameworks/libSDL3.dylib"
    install_name_tool -id @rpath/libSDL3.dylib "$C/Frameworks/libSDL3.dylib" 2>/dev/null
fi
printf '%s\n' "$ISO" > "$C/Resources/disc-folder.txt"

# the app's entry: finds the discs, keeps the last two runs' logs, then becomes the game
cat > "$C/MacOS/Brigandine" <<'EOF'
#!/bin/bash
C="$(cd "$(dirname "$0")/.." && pwd)"
ISO="$(cat "$C/Resources/disc-folder.txt")"
DATA="$HOME/Library/Application Support/PortGamePC/Brigandine"
mkdir -p "$DATA"
D1=$(ls "$ISO/Disc 1/"*.bin 2>/dev/null | head -1)
D2=$(ls "$ISO/Disc 2/"*.bin 2>/dev/null | head -1)
if [ -z "$D1" ]; then
    osascript -e "display alert \"Brigandine\" message \"No Disc 1 image in $ISO/Disc 1/. Run tools/make_mac_app.sh again with the disc folder.\"" >/dev/null 2>&1
    exit 1
fi
[ -f "$DATA/last-run.log" ] && mv -f "$DATA/last-run.log" "$DATA/previous-run.log"
exec "$C/MacOS/brigandine-game" "$D1" ${D2:+"$D2"} >"$DATA/last-run.log" 2>&1
EOF
chmod +x "$C/MacOS/Brigandine"

# icon: drawn here (a gold "B" on a dark blue tile), nothing taken from the game
cat > "$TMP/icon.swift" <<'EOF'
import AppKit
let out = CommandLine.arguments[1]
for (name, px) in [("16", 16), ("32", 32), ("128", 128), ("256", 256), ("512", 512)] {
    for scale in [1, 2] {
        let s = CGFloat(px * scale)
        let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(s), pixelsHigh: Int(s), bitsPerSample: 8,
                                   samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
                                   bytesPerRow: 0, bitsPerPixel: 0)!
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
        let m = s * 0.09, r = NSRect(x: m, y: m, width: s - 2 * m, height: s - 2 * m)
        let tile = NSBezierPath(roundedRect: r, xRadius: s * 0.2, yRadius: s * 0.2)
        NSGradient(starting: NSColor(red: 0.16, green: 0.22, blue: 0.42, alpha: 1),
                   ending: NSColor(red: 0.05, green: 0.07, blue: 0.16, alpha: 1))!.draw(in: tile, angle: -90)
        NSColor(red: 0.85, green: 0.70, blue: 0.36, alpha: 1).setStroke()
        tile.lineWidth = max(1, s * 0.018); tile.stroke()
        let font = NSFont(name: "Georgia-Bold", size: s * 0.58) ?? NSFont.boldSystemFont(ofSize: s * 0.58)
        let shadow = NSShadow(); shadow.shadowColor = NSColor(white: 0, alpha: 0.6)
        shadow.shadowOffset = NSSize(width: 0, height: -s * 0.012); shadow.shadowBlurRadius = s * 0.02
        let attr: [NSAttributedString.Key: Any] = [.font: font, .shadow: shadow,
            .foregroundColor: NSColor(red: 0.93, green: 0.79, blue: 0.45, alpha: 1)]
        let t = NSAttributedString(string: "B", attributes: attr), ts = t.size()
        t.draw(at: NSPoint(x: (s - ts.width) / 2, y: (s - ts.height) / 2 + s * 0.01))
        NSGraphicsContext.restoreGraphicsState()
        let file = scale == 1 ? "icon_\(name)x\(name).png" : "icon_\(name)x\(name)@2x.png"
        try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: out + "/" + file))
    }
}
EOF
mkdir -p "$TMP/Brigandine.iconset"
if swift "$TMP/icon.swift" "$TMP/Brigandine.iconset" 2>"$TMP/icon.log" &&
   iconutil -c icns "$TMP/Brigandine.iconset" -o "$C/Resources/Brigandine.icns"; then :
else echo "(icon skipped: $(head -1 "$TMP/icon.log"))" >&2; fi

VERSION="$(git -C "$ROOT" describe --tags --always 2>/dev/null || echo dev)"
cat > "$C/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key><string>Brigandine</string>
    <key>CFBundleDisplayName</key><string>Brigandine</string>
    <key>CFBundleIdentifier</key><string>io.github.portgamepc.brigandine</string>
    <key>CFBundleExecutable</key><string>Brigandine</string>
    <key>CFBundleIconFile</key><string>Brigandine</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>${VERSION}</string>
    <key>CFBundleVersion</key><string>${VERSION}</string>
    <key>LSMinimumSystemVersion</key><string>11.0</string>
    <key>LSApplicationCategoryType</key><string>public.app-category.role-playing-games</string>
    <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
EOF

# install_name_tool breaks the signatures: sign again (ad hoc, for this Mac)
codesign --force --sign - "$C/Frameworks/"*.dylib "$C/MacOS/brigandine-game" >/dev/null 2>&1
codesign --force --sign - "$TMP/Brigandine.app" >/dev/null 2>&1

mkdir -p "$(dirname "$APP")"
[ -d "$APP" ] && rm -rf "${APP:?}"
mv "$TMP/Brigandine.app" "$APP"
touch "$APP"                                     # Finder and the Dock pick up the new icon
echo "made $APP"
echo "  game:  $(git -C "$ROOT" log -1 --format='%h %s' 2>/dev/null || echo '?')"
echo "  discs: $ISO"

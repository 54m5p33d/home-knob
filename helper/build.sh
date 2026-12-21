#!/bin/bash
# Builds "Knob Helper.app" as one universal app (Intel and Apple Silicon). Needs only Apple's Command Line Tools.
set -e; cd "$(dirname "$0")"; out="build/Knob Helper.app"; rm -rf build; mkdir -p "$out/Contents/MacOS"
for a in x86_64 arm64; do swiftc -O -target $a-apple-macos12.0 -o build/KnobHelper-$a KnobHelper.swift -framework AppKit -framework EventKit -framework IOKit -framework ServiceManagement -framework WebKit; done
lipo -create build/KnobHelper-x86_64 build/KnobHelper-arm64 -output "$out/Contents/MacOS/KnobHelper"; rm build/KnobHelper-*
cp Info.plist "$out/Contents/"; mkdir -p "$out/Contents/Resources"; cp KnobHelper.icns "$out/Contents/Resources/"
codesign --force --sign - "$out"   # ad-hoc signature, so macOS can remember the calendar permission
lipo -info "$out/Contents/MacOS/KnobHelper"; echo "built: $out"

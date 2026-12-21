#!/bin/bash
# Builds KnobHelper.exe for Windows on Intel/AMD (x64) and ARM, from a Mac or Linux. Needs Go (go.dev).
# Optional: put an icon and manifest into the .exe with go-winres (github.com/tc-hib/go-winres) first;
# it writes rsrc_windows_*.syso files, which go build picks up. The tray icon works without it.
set -e; cd "$(dirname "$0")"; export CGO_ENABLED=0; mkdir -p build
GOOS=windows GOARCH=amd64 go build -trimpath -ldflags "-s -w -H windowsgui" -o build/KnobHelper-x64.exe .
GOOS=windows GOARCH=arm64 go build -trimpath -ldflags "-s -w -H windowsgui" -o build/KnobHelper-arm64.exe .
ls -la build

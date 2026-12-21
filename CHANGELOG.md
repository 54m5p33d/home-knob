# home-knob 1.0

The first full release: custom firmware for the Elecrow CrowPanel 2.1" ESP32-S3 rotary display, and helper apps for Mac and Windows.

## Highlights

- **Works with any computer over USB, no install.** It is a keyboard, media keys and a scroll wheel at once. The App dial changes profile for browsers, photo, video and code apps.
- **Spotify.** Full-screen cover art. Turn for volume (faster when you turn faster), press and turn to skip. The next and previous covers load ahead.
- **Weather.**
  - Now: the most useful fact first, then feels-like, wind and UV.
  - Next 12 hours: a temperature curve and rain bars.
  - Next days: low-to-high range bars.
  - The round clock draws upcoming rain as an arc on the dial.
- **Home Assistant.**
  - Lights, switches and scenes, with press to switch and press and turn to dim.
  - The doorbell wakes the knob and shows the camera picture.
  - Works with a non-admin Home Assistant user.
- **Computer screen** (with Knob Helper):
  - Next meeting with one-press Join.
  - An overview of CPU, memory, battery and network, and live views with two-minute charts.
- **Sleep that knows where it is.** At an awake computer it stays on your screen and only dims, and goes off when the computer sleeps. On a charger it returns to the clock, dims, then switches off. Night hours are optional.
- **Settings page** on the knob:
  - Tabs: a sidebar on desktop, a top bar on phones.
  - Device stats.
  - Home Assistant device picker.
  - Firmware updates over Wi-Fi.
- **60 fps transitions** and fast input. A smoke test runs after every flash.

## Downloads

| File | What it is |
|---|---|
| `home-knob-1.0-full.bin` | Complete flash image for a first install: `python -m esptool --chip esp32s3 write_flash 0 home-knob-1.0-full.bin` |
| `home-knob-1.0-update.bin` | Update for a knob already running home-knob: upload it on the settings page (Device tab) |
| `Knob-Helper-1.0-mac.zip` | Mac menu-bar helper, universal (Intel and Apple Silicon), macOS 12 or later |
| `Knob-Helper-1.0-windows-x64.exe` | Windows tray helper for Intel and AMD PCs |
| `Knob-Helper-1.0-windows-arm64.exe` | Windows tray helper for ARM PCs |
| `SHA256SUMS.txt` | Checksums |

## Notes

- **The helpers are not signed by a registered developer.**
  - On a Mac: right-click Knob Helper and choose **Open** the first time.
  - On Windows: SmartScreen may ask you to confirm with **More info → Run anyway**.
  - On a work computer, ask your IT team first.
- **Windows meetings** come from classic Outlook while it is open. The new Outlook app has no interface for this.
- **Security:** see [SECURITY.md](SECURITY.md) for the design and known limitations, including unencrypted storage on the knob and unsigned firmware updates.

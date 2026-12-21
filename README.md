<h1 align="center">home-knob</h1>

<p align="center"><b>A round desk knob for your computer, your music and your home.</b><br>
Custom firmware for the Elecrow CrowPanel 2.1" ESP32-S3 rotary display: 480 × 480 round touch screen, a clicking knob, Wi-Fi and USB.</p>

<p align="center"><img src="docs/images/hero.png" alt="Round clock with rain arc, hourly forecast, home launcher and timer" width="100%"></p>

<p align="center">
<img alt="Version 1.0" src="https://img.shields.io/badge/version-1.0-FF6838">
<img alt="ESP-IDF 5.5" src="https://img.shields.io/badge/ESP--IDF-5.5-E7352C">
<img alt="LVGL 9.3" src="https://img.shields.io/badge/LVGL-9.3-2E6BD7">
<img alt="ESP32-S3" src="https://img.shields.io/badge/chip-ESP32--S3-555">
<img alt="License MIT" src="https://img.shields.io/badge/license-MIT-2EA44F">
</p>

---

## What it does

- **Works with any computer, no install.** Plugged in over USB it is a keyboard, a media controller and a scroll wheel at once. That works on locked-down work computers too, because nothing needs to be installed.
- **Spotify with cover art.** It shows the cover full screen, with title and artist. Turn the knob for volume; press and turn to skip.
- **Weather.** It shows now, the next 12 hours and the next days. The round clock draws upcoming rain as an arc on the dial.
- **Your Mac, on the knob.** The optional Knob Helper menu-bar app sends your next meeting (press to join Teams, Zoom or Meet), CPU, memory and battery, and the app in front, so the App dial switches to the right controls by itself.
- **Home Assistant.** It can switch and dim lights and run scenes. When someone rings the doorbell, the knob wakes and shows the camera picture.
- **Clocks, timer and call controls.** Digital and round clocks, a 60-minute timer, and Teams shortcuts for mic, camera, hand and leave.
- **Fast and smooth.** Screen changes run at 60 frames a second, and the knob responds in about 20–40 ms.
- **Set up from your phone.** It has a settings page on Wi-Fi, takes firmware updates over Wi-Fi, and goes back to the previous version if an update does not start.

## Screens

| | | |
|:-:|:-:|:-:|
| <img src="docs/images/home.png" width="240"><br>**Home**: turn to pick a screen | <img src="docs/images/clock-digital.png" width="240"><br>**Digital clock**: with the next rain | <img src="docs/images/clock-round.png" width="240"><br>**Round clock**: rain drawn on the dial |
| <img src="docs/images/weather-now.png" width="240"><br>**Weather now**: the one fact that matters first | <img src="docs/images/weather-hours.png" width="240"><br>**Next 12 hours**: temperature curve and rain bars | <img src="docs/images/weather-days.png" width="240"><br>**Next days**: ranges on one shared scale |
| <img src="docs/images/timer.png" width="240"><br>**Timer**: turn to set, press to start | <img src="docs/images/call.png" width="240"><br>**Call**: Teams mic, camera, hand, leave | <img src="docs/images/dial.png" width="240"><br>**App dial**: scroll, zoom, tabs, undo |
| <img src="docs/images/pc-meeting.png" width="240"><br>**Next meeting**: press to join | <img src="docs/images/pc-stats.png" width="240"><br>**This Mac**: CPU, memory, battery, network | <img src="docs/images/smart.png" width="240"><br>**Smart home**: lights, switches, scenes |
|  <img src="docs/images/doorbell.png" width="240"><br>**Doorbell**: wakes and shows who is there | <img src="docs/images/sleep.png" width="240"><br>**Sleep**: dim, off and night hours | <img src="docs/images/pc-live.png" width="240"><br>**Live view**: the last two minutes behind the number |

## Controls

| | Knob | Touch |
|---|---|---|
| Move between screens or pages | Turn | Swipe sideways |
| Act (play, start, switch) | Press | Tap the button |
| Back to Home | Hold | Hold |
| Skip a song / dim a light | Press and turn | Swipe on the cover |
| Adjust a value | Turn (on Music, Timer, Brightness) | Drag along the rim |

**Sleep.** Plugged into a computer that is awake, the knob stays on the screen you left and only dims; it goes off when the computer sleeps. On a charger it returns to the clock, dims, then goes off. When the screen is off, the first touch or turn only wakes it, so nothing happens by accident.

## Knob Helper for Mac (optional)

A small menu-bar app in [`helper/`](helper/), built as one universal app for Intel and Apple Silicon Macs. It needs only Apple's Command Line Tools:

```bash
helper/build.sh
```

Open `helper/build/Knob Helper.app`. It offers to move itself into the Applications folder in your home folder (no admin password). Allow calendar access when asked, and switch on **Start at login** in its menu. **Open knob settings…** turns on the knob's settings page and opens it already unlocked. It finds the knob on USB by itself and needs no admin rights. Meeting links are read from the event's URL, location or notes, and the helper opens them only when you press Join on the knob.

## Hardware

- [Elecrow CrowPanel 2.1" HMI ESP32 Rotary Display](https://www.elecrow.com/): an ESP32-S3 with 16 MB flash and 8 MB PSRAM, a ST7701 480 × 480 RGB panel, CST8xx touch and a rotary encoder with push.
- A USB-C cable to your computer, or any USB power supply if you only need Wi-Fi features.

## Getting started

1. Install [ESP-IDF 5.5](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/get-started/).
2. Flash `home-knob-1.0-full.bin` from the [latest release](../../releases/latest), or build and flash it yourself. See [docs/SETUP.md](docs/SETUP.md) for the details, including how to back up the factory firmware first.
3. On the knob, open **Settings → Wi-Fi** and scan the QR code with your phone to join the knob's setup network and pick your Wi-Fi.
4. Open **Settings → Settings page** for an address and a code. Use the page to set weather location, time zone, which screens appear, sleep times, Spotify and Home Assistant.

## Knob Helper for Windows (optional)

A tray app in [`helper-win/`](helper-win/). It's a single program with nothing to install first and no administrator rights needed. Build it with [Go](https://go.dev) from any computer:

```bash
helper-win/build.sh
```

Copy `KnobHelper-x64.exe` (or `-arm64` for ARM laptops) to the PC and run it. It offers to install itself for your user only, in `%LOCALAPPDATA%\Programs\Knob Helper`, and to start when you sign in. It sends CPU, memory, battery and network, the app in front (so the App dial switches profile by itself), and your next meeting from classic Outlook, if Outlook is open, with its Teams, Zoom, Meet or Webex link for one-press Join. It reads Outlook through Outlook's own interface and never starts Outlook itself. The new Outlook app has no such interface, so it isn't supported. **Knob settings…** in its tray menu opens the knob's settings page, already unlocked. Work computers may block unsigned programs: ask your IT team first.

## Architecture

```
firmware/main/
  main.c     screens, input handling, transitions, sleep
  display.c  RGB panel driver: two full pictures mixed line by line for 60 fps slides and circular reveals
  input.c    knob (hardware pulse counter), button and touch over I2C
  usb.c      USB keyboard, media keys, scroll wheel and a serial console (TinyUSB)
  net.c      Wi-Fi, phone setup network with captive page, settings web server, updates over Wi-Fi
  cloud.c    weather (Open-Meteo) and Spotify (Web API, PKCE sign-in), cover download and cache
  ha.c       Home Assistant over its websocket API, doorbell pictures
  web.html   the settings page, served by the knob
helper/      Knob Helper, the optional Mac menu-bar app (Swift)
helper-win/  Knob Helper for Windows, a tray app (Go)
tools/       flashing script, screenshot and test tool, icon generator
```

LVGL draws a screen once into a hidden picture. The panel's line feeder then mixes the old and new pictures while the frame scans out, so transitions cost no extra drawing and never tear.

## Privacy and security

- **No cloud of its own.** The knob talks only to Open-Meteo, Spotify (if you sign in) and your own Home Assistant.
- **Settings page protection.** The page needs a 6-digit code shown on the knob's screen. It locks after wrong guesses and closes itself when unused.
- **Spotify sign-in uses PKCE.** No client secret is stored, and you sign in in your own browser.

See [SECURITY.md](SECURITY.md) for the details and known limitations.

## Credits

- [LVGL](https://lvgl.io) for drawing, [ESP-IDF](https://github.com/espressif/esp-idf) and [TinyUSB](https://github.com/hathach/tinyusb).
- [Familjen Grotesk](https://github.com/Familjen-Sthlm/Familjen-Grotesk) typeface (SIL Open Font License 1.1, see [LICENSES](LICENSES/)).
- The panel start-up sequence follows Elecrow's published example for this board.
- Weather data by [Open-Meteo](https://open-meteo.com) (CC BY 4.0).

Not affiliated with Elecrow, Spotify, Microsoft or Home Assistant.

## License

[MIT](LICENSE) for the code. The font is under the SIL Open Font License 1.1.

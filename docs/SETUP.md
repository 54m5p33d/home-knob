# Setup

## 1. Tools

- ESP-IDF 5.5 ([install guide](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/get-started/)), installed in `~/esp/esp-idf`.
- Python with `pyserial` for the helper scripts: `pip install pyserial pillow`.

ESP-IDF cannot build in a folder whose path contains spaces. The flashing script copies the firmware into a build folder you choose.

## 2. Back up the factory firmware (optional, recommended)

Hold **BOOT**, press **RESET**, release **BOOT**, then:

```bash
python -m esptool --chip esp32s3 read_flash 0 0x1000000 factory-backup.bin
```

Keep this file to yourself. It can contain Wi-Fi details saved by the demo firmware.

## 3. Build and flash

```bash
KNOB_BUILD=~/knob-build tools/flash.sh
```

The first time, put the board into programming mode with BOOT and RESET as above. After that the script asks a running knob to restart in programming mode by itself. If that ever fails, hold the knob down while plugging in the cable.

## 4. Wi-Fi

On the knob: **Settings → Wi-Fi → Set up**.

1. Scan the first QR code with your phone. It joins the knob's own setup network, which has a random password shown only on the screen.
2. The settings page opens. Pick your Wi-Fi and enter its password there; it never leaves your phone and the knob.

## 5. Settings page

On the knob: **Settings → Settings page → Turn on**. Open the address shown and enter the 6-digit code.

| Section | What it sets |
|---|---|
| Screens on Home | which screens appear in the ring |
| Display, Sleep | brightness, clock style, dim and off times, night hours |
| Computer | Mac (Cmd) or Windows (Ctrl) shortcuts |
| Time zone, Weather | your zone, and a place for the forecast |
| Spotify | sign-in (needs Spotify Premium and a free developer app, steps on the page) |
| Home Assistant | address and access token, then which lights, scenes and doorbell to show |
| Firmware | install a new `.bin` over Wi-Fi |

The page closes after 10 minutes unused. It gets a new code each time you turn it on.

## 6. Home Assistant

1. In Home Assistant, create a separate user for the knob (not an administrator).
2. Sign in as that user. Go to **Profile → Security → Long-lived access tokens → Create token**.
3. On the knob's settings page, enter your Home Assistant address (for example `http://homeassistant.local:8123`, or its IP address) and the token. Choose **Connect**.
4. Choose **Find devices**. Tick up to 8 controls, then pick the doorbell entity and its camera. Choose **Save choices**.

For UniFi Protect doorbells, the doorbell is usually `event.<name>_doorbell` or `binary_sensor.<name>_doorbell`, and the camera is `camera.<name>_high` or similar.

## 7. Updates

- Over USB: run `tools/flash.sh` again.
- Over Wi-Fi: build, then upload `build/desk_knob.bin` on the settings page.

If new firmware does not start, the knob goes back to the previous version.

## Smoke test

`tools/flash.sh` runs `tools/smoke.py` after every flash. It checks that everything that worked before still works, and the flash ends with an error if anything fails:
- all background tasks are running, and there was no crash
- Wi-Fi, weather and Home Assistant are connected
- a Spotify cover loads while music plays
- memory and network connections are within safe limits
- the settings page answers, and refuses requests without the code
- every screen renders (compared with reference pictures saved on the first run in `tools/smoke-ref/`)

Run it on its own with `python tools/smoke.py`. Use `--update-refs` after intended visual changes, and `KNOB_SMOKE=0` to skip it.

## Making a release

1. Flash and let the smoke test pass: `tools/flash.sh`.
2. Set the version in `firmware/main/main.c` (`VERSION`) and add a `# home-knob X.Y` section at the top of `CHANGELOG.md`.
3. Commit, then tag and push: `git tag vX.Y && git push origin vX.Y`.

GitHub then builds the firmware, the Mac helper and both Windows helpers (`.github/workflows/release.yml`), and publishes the release with those files, checksums, and that version's notes from the changelog. To rebuild an existing release, open **Actions → Release → Run workflow** and enter its tag.

## Test tool

`tools/knob.py` sends simulated input and saves screenshots over the USB serial port:

```bash
python tools/knob.py /dev/cu.usbmodemXXXX shots "open 5" "wait 1" "png weather" "turn 1" "png hours"
```

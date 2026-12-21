# Security

## Reporting

Please report security problems privately through GitHub's **Report a vulnerability** button on this repository, not as a public issue.

## Design

- **Settings page:** served on the local network only.
  - It needs a 6-digit code shown on the knob's screen.
  - After 5 wrong codes it locks for a minute. After 3 lockouts it closes, and a new code is needed from the knob.
  - It closes itself after 10 minutes unused.
  - Pages from other websites cannot use it, because it requires a custom header.
- **Phone setup network:** WPA2, with a random 8-digit password shown only on the screen. Requests on this network are the only ones that skip the code.
- **Spotify:** sign-in uses Authorization Code with PKCE.
  - No client secret is stored.
  - Only a refresh token is kept on the device.
  - Connections verify server certificates.
- **Home Assistant:**
  - Use a token from a dedicated, non-admin Home Assistant user.
  - The token is never sent back by the settings page or written to logs.
- **Updates:** firmware updates fall back to the previous version if the new one fails to start.

## Known limitations

- **Plain HTTP on the local network.** The settings page uses plain HTTP. So does Home Assistant unless you give an `https://` address. Anyone able to watch your Wi-Fi traffic could read the page code or the Home Assistant token.
- **Unencrypted storage.** Secrets (Wi-Fi password, Spotify refresh token, Home Assistant token) are stored unencrypted. Someone with physical access and a USB cable can read them. ESP32-S3 flash encryption fixes this, but it is not enabled by default because it changes how the board is flashed.
- **Unsigned updates.** Firmware updates are not signed. Anyone who knows the current settings page code can install firmware, and the knob acts as a USB keyboard. Keep the page off when you do not need it. Signed updates are planned.
- **USB console.** The serial console (used by the test tool and Knob Helper) accepts simulated input from any program on the connected computer. A program on that computer can also ask the knob to open its settings page and get the page code. It cannot read stored secrets such as tokens or the Wi-Fi password.

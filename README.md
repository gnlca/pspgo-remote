# PSP Mac Controller

Turn a **PSP Go** into a wireless remote for your Mac: the analog stick drives the cursor, the buttons map to clicks and keyboard shortcuts, and the built-in microphone dictates straight into [Superwhisper](https://superwhisper.com).

It is two pieces of software:

- **`psp/`**: a homebrew app for the PSP (C, PSPSDK). It reads the controls and the microphone and sends them to the Mac over Wi-Fi.
- **`mac/`**: a small menu-bar app for macOS (Swift). It receives the stream and turns it into mouse, keyboard and audio input.

The PSP talks to the Mac either directly on your local network (**LAN**) or from anywhere through a **Cloudflare Tunnel**. Either way the traffic is authenticated and encrypted end to end with a pre-shared 256-bit key.

---

## What you need

| | |
|---|---|
| **PSP Go** | Running a custom firmware that can launch homebrew and load kernel modules, such as [ARK-4](https://github.com/PSP-Archive/ARK-4). Other PSP models work too, without the slide-to-lock feature and only with an external mic. |
| **Mac** | macOS 13 or later, with the Xcode Command Line Tools (`xcode-select --install`). |
| **PSP toolchain** | [PSPDEV](https://pspdev.github.io/) (`psp-gcc`, `psp-config`, PSPSDK with mbedTLS). Only needed to build the PSP app. |
| **Python 3** | For the install script (preinstalled on macOS). |
| **Wi-Fi** | A **2.4 GHz** network that the PSP can join (802.11b; WPA2-AES or WPA, not WPA3-only). A phone hotspot works fine. |
| *Optional* | [Superwhisper](https://superwhisper.com) for dictation, [BlackHole 2ch](https://existential.audio/blackhole/) for live dictation, [cloudflared](https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/) for remote use. |

---

## Setup

### 1. Build and start the Mac app

```sh
sh mac/build.sh
mv "dist/PSP Go Remote.app" ~/Applications/
open ~/Applications/"PSP Go Remote.app"
```

The script builds a universal binary (Apple silicon + Intel). It signs it with your Apple Development certificate if you have one, otherwise ad-hoc. Set `CODESIGN_IDENTITY` to pick a specific certificate.

Then grant the permissions macOS asks for:

- **System Settings → Privacy & Security → Accessibility**: enable *PSP Go Remote*, so it can move the mouse and type.
- **Local Network**: allow it when prompted, and allow incoming connections if the firewall asks.

The app lives in the menu bar and listens on TCP port **45873**.

### 2. Build the PSP app

```sh
make -C psp/slidebridge   # kernel helper that reads the PSP Go slide switch
make -C psp               # the remote app -> psp/EBOOT.PBP
```

### 3. Install on the PSP and pair

1. On the PSP go to **Settings → USB Connection** and plug it into the Mac.
2. Run:

   ```sh
   python3 install-psp.py "/Volumes/<PSP volume name>" --mode auto
   ```

   The script:
   - generates a random **256-bit pairing key** on first run and stores it in `~/Library/Application Support/PSP Go Remote/remote.cfg`;
   - writes your Mac's current LAN IP into the config;
   - copies the app, the slide helper and the same config to `PSP/GAME/PSPGOREMOTE/` on the console.
3. Eject the volume, exit USB mode, and **restart the Mac app** so it loads the new key.

`--mode` can be `lan` (direct only), `tunnel` (Cloudflare only) or `auto` (tries LAN first, then the tunnel). Run the script again whenever your Mac's IP changes. The existing key is kept.

### 4. Connect the PSP to Wi-Fi

On the PSP, go to **Settings → Network Settings → Infrastructure Mode** and save a connection to a network that can reach the Mac. The app uses **profile 1** by default. On the error/retry screen you can pick another profile with **← / →** and switch the route mode with **R**.

### 5. Launch

Turn on the **WLAN switch** and open **Game → System Storage → PSP Go Remote**. The top-right status shows `SYNCING`, then `LAN` or `TUNNEL` once it is connected.

---

## Optional: use it from anywhere (Cloudflare Tunnel)

The PSP can reach the Mac through a public hostname over TLS 1.2 (`wss://<your-hostname>/ws`). You need a domain on Cloudflare.

```sh
brew install cloudflared
cloudflared tunnel login
cloudflared tunnel create psp-remote
cloudflared tunnel route dns psp-remote psp.example.com
```

Create `~/.cloudflared/psp-remote.yml`:

```yaml
tunnel: <TUNNEL-UUID>
credentials-file: /Users/<you>/.cloudflared/<TUNNEL-UUID>.json
ingress:
  - hostname: psp.example.com
    service: http://127.0.0.1:45873
  - service: http_status:404
```

Run it (or install it as a service with `cloudflared service install`):

```sh
cloudflared tunnel --config ~/.cloudflared/psp-remote.yml run
```

Then reinstall with the hostname:

```sh
python3 install-psp.py "/Volumes/<PSP volume name>" --tunnel psp.example.com --mode auto
```

---

## Controls

Mental model: **L = Cmd / back / take**, **R = Shift / forward / put**. The same button does mirrored things with L and with R.

| Button | Alone | Hold **L** | Hold **R** |
|---|---|---|---|
| Analog stick | Move cursor (magnetic snap to buttons) | **Scroll** | — |
| × | Left click / drag | Cut (`⌘X`) | Shift-click (extend selection) |
| ○ | Right click | Copy (`⌘C`) | Paste (`⌘V`) |
| □ | Backspace (hold: whole words) | Undo (`⌘Z`) | Redo (`⇧⌘Z`) |
| △ | Superwhisper: hold to talk, tap to lock, ○ to cancel | — | — |
| D-pad | Arrow keys | Word / document jump (`⌥` / `⌘` arrows) | Select (`⇧` arrows) |
| START | Return | `⌘↩` | `⇧↩` |
| SELECT | Space (tap) · precise cursor (hold) | Close window (`⌘W`) | — |
| L / R | **Double-tap**: previous / next desktop (`⌃←` / `⌃→`) | | |

Hold **L + R**: D-pad selects whole words or to the start/end of the document, × = Select All (`⌘A`), ○ = Esc.

Switching desktops needs at least two Spaces and the shortcuts enabled in **System Settings → Keyboard → Keyboard Shortcuts → Mission Control**.

**PSP Go slide:** closing the screen over the buttons locks the controls. Open it to unlock. HOLD does the same.

---

## Dictation (Superwhisper)

- **Default (file mode):** hold △ and talk. When you let go, the Mac saves the audio as a WAV file and hands it to Superwhisper for transcription.
- **Live mode:** turn on *Live Superwhisper (virtual mic)* in the menu-bar app. While △ is held, the Mac routes the PSP audio into a virtual microphone (**BlackHole 2ch** or **Jump Desktop Microphone**) and starts Superwhisper's live recording. Your normal input device is restored afterwards.

---

## Configuration reference

`remote.cfg` (on the Mac and in `PSP/GAME/PSPGOREMOTE/` on the console, written by the install script):

| Key | Meaning |
|---|---|
| `key` | 64 hex chars, the shared pairing secret. **Keep it private.** |
| `host` | Mac LAN IP |
| `tunnel` | Cloudflare hostname (optional) |
| `mode` | `auto`, `lan` or `tunnel` |
| `profile` | PSP Wi-Fi profile number (default `1`) |
| `privacy` | `1` (default) masks the hostname on screen, handy for screen recordings; `0` shows it |
| `port` | Mac listening port (default `45873`, Mac side only) |

---

## Security

- The PSP and the Mac prove to each other that they hold the same 256-bit key (HMAC-SHA256 challenge with fresh nonces). A session key is then derived, and every frame is encrypted with **AES-256-GCM** with a counter that blocks replays.
- The scheme only uses symmetric cryptography, so it holds up against known quantum attacks too.
- Over the tunnel this runs inside TLS 1.2. Cloudflare only ever sees ciphertext.
- Never commit or share `remote.cfg`. This repo's `.gitignore` excludes it.

---

## Troubleshooting

- **Cursor doesn't move:** check the Accessibility permission, then restart the app.
- **`Mac LAN unreachable`:** the Mac IP changed (rerun the install script) or the firewall blocks port 45873.
- **`Tunnel pairing failed` / `LAN pairing failed`:** the keys differ. Rerun the install script and restart the Mac app.
- **`Create a Wi-Fi profile` / `Wi-Fi profile failed`:** save a network in Infrastructure Mode. Make sure it is 2.4 GHz and not WPA3-only.
- **Logs:** `~/Library/Logs/PSPGoRemote/app.log`.

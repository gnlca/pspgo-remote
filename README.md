# PSPGo Remote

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
| **PSP toolchain** | [PSPDEV](https://pspdev.github.io/) (`psp-gcc`, `psp-config`, PSPSDK with mbedTLS). Only needed if you build from source. |
| **Python 3** | For the install script (preinstalled on macOS). |
| **Wi-Fi** | A **2.4 GHz** network that the PSP can join (802.11b; WPA2-AES or WPA, not WPA3-only). A phone hotspot works fine. |
| *Optional* | [Superwhisper](https://superwhisper.com) for dictation, [BlackHole 2ch](https://existential.audio/blackhole/) for live dictation, [cloudflared](https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/) for remote use. |

---

## Quick install (prebuilt, no toolchain)

1. Download `pspgo-remote-*-macos.zip` from [Releases](../../releases/latest) and unzip it.
2. Install and open the Mac app:

   ```sh
   cd pspgo-remote
   xattr -dr com.apple.quarantine "PSP Go Remote.app"   # the app is ad-hoc signed, not notarized
   mv "PSP Go Remote.app" ~/Applications/
   open ~/Applications/"PSP Go Remote.app"
   ```

   Grant **Accessibility** and **Local Network** access (see step 1 below).
3. Put the PSP in **Settings → USB Connection**, plug it in and run:

   ```sh
   python3 install-psp.py "/Volumes/<PSP volume name>" --mode auto
   ```

4. Eject, **restart the Mac app**, then follow steps 4–5 below (Wi-Fi profile and launch).

Prefer to build it yourself? Use the full setup below.

---

## Setup (from source)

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

If the PSP does not find or join your network, see the [Wi-Fi firmware](psp/firmware/README.md) for ARK-4.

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
- **`Create a Wi-Fi profile` / `Wi-Fi profile failed`:** save a network in Infrastructure Mode. Make sure it is 2.4 GHz and not WPA3-only. For networks the PSP cannot find or join, see the [Wi-Fi firmware](psp/firmware/README.md).
- **Logs:** `~/Library/Logs/PSPGoRemote/app.log`.

---

## Build it with a coding agent

Paste this into Claude Code, Codex, Cursor or a similar agent, opened in a clone of this repo, with the PSP Go plugged in over USB:

```text
Set up PSPGo Remote from this repository on my Mac and my PSP Go.

1. Read README.md fully before doing anything.
2. Check prerequisites: macOS 13+, Xcode Command Line Tools, Python 3. If I want to build the
   PSP app from source, install PSPDEV (https://pspdev.github.io/) and verify `psp-config` works;
   otherwise use the prebuilt EBOOT.PBP and slidebridge.prx from the latest GitHub release.
3. Build the Mac app with `sh mac/build.sh`, move it to ~/Applications, open it, and tell me
   exactly which permissions to grant (Accessibility, Local Network). Wait for my confirmation.
4. Build the PSP app (`make -C psp/slidebridge && make -C psp`) or place the prebuilt files at
   psp/EBOOT.PBP and psp/slidebridge/slidebridge.prx.
5. Ask me to put the PSP in USB mode, find the mounted volume (it contains PSP/GAME), then run
   `python3 install-psp.py "<volume>" --mode auto`. Eject the volume safely afterwards.
6. Restart the Mac app so it loads the new pairing key.
7. Optional, only if I ask for remote access: set up a Cloudflare Tunnel as in the README and
   rerun the install script with `--tunnel <hostname>`.
8. Walk me through creating a 2.4 GHz Wi-Fi profile on the PSP and launching the app, then use
   ~/Library/Logs/PSPGoRemote/app.log to confirm the controller connected.

Rules: never print, commit or upload remote.cfg or the pairing key; never commit build outputs;
ask before changing anything outside this repo except ~/Applications and the PSP volume.
```

# ARK-4 with Wi-Fi for current networks

This is ARK-4 v42069r206 with a fix for the PSP's own Wi-Fi driver. It works in every game and app, and needs no plugin or change to the router.

## What it fixes

| Problem on the original firmware | Change |
|---|---|
| Many networks are missing from the scan | The driver accepts beacons up to 2048 bytes, not 384 |
| Networks offering both WPA and WPA2 are refused | The driver keeps WPA2 when both are offered |
| Networks and hotspots that require 802.11g are refused | The chip asks to join as 802.11g |
| Joining fails when the router sends its beacons at 6 Mbps, which the chip does not receive | The chip asks the network for an answer and uses that instead of a beacon |
| On those networks the connection goes silent and drops | The driver no longer lets the chip enter power save, so Wi-Fi may use more battery |

## What it does not fix

The PSP still needs a **2.4 GHz** network that accepts **WPA2-AES** and the old 802.11b rates. It does not join 5 or 6 GHz, WPA3-only or company (802.1X) networks. Hotel-style login pages may not work.

## Tested on

One PSP Go on 6.61 with ARK-4 v42069r206, with a FRITZ!Box in WPA2+WPA3 mode and an iPhone hotspot. The final version ran for over 14 minutes on the FRITZ!Box without a drop. Other models are untested. If the driver or Wi-Fi chip firmware is different, the fix leaves that part unchanged.

## Install

You need ARK-4 **v42069r206** already working on the PSP. Do not use this file with another ARK version.

1. Connect the PSP over USB and open `PSP/SAVEDATA/ARK_01234`.
2. Copy its `FLASH0.ARK` to your computer as a backup, then replace it with the one in this folder.
3. Turn off any other Wi-Fi fix in `PLUGINS.TXT`.
4. Eject the PSP, power it off completely (standby is not enough) and open **ARK Loader**.

To undo it, put your backup back and repeat step 4.

ARK starts again from ARK Loader after each full power-off. ARK's own [cIPL Flasher](https://github.com/PSP-Archive/ARK-4/wiki/cIPL) makes it permanent. It rewrites the PSP's boot code, and if that fails the PSP needs special hardware to recover, so test the Wi-Fi first and read ARK's guide.

### If "Resume Game" never goes away on a PSP Go

ARK keeps a paused game by default. In `ARK_01234/SETTINGS.TXT`, set `always, hibblock, off`. To make PSP Go Remote quit instead of pausing, also add this at the end:

```text
ef0:/PSP/GAME/PSPGOREMOTE/EBOOT.PBP, disablepause, on
```

Then press **SELECT** on the PSP home menu, choose **Advanced VSH Menu → Delete Hibernation**, and restart with **Reset VSH**.

## Build it yourself

With Docker, Git and Python 3, and the original `FLASH0.ARK` from the ARK-4 v42069r206 release:

```sh
./build.sh official/FLASH0.ARK output/FLASH0.ARK
```

This downloads the ARK-4 source, applies [`ark4-wifi.patch`](ark4-wifi.patch) and produces the same file as the one in this folder. [`chip_patch.py`](chip_patch.py) shows how the values for the Wi-Fi chip are generated.

## Credits and license

- [ARK-4](https://github.com/PSP-Archive/ARK-4) by the PSP-Archive team. Its core source files carry the GNU GPL, and the patch follows the same terms. The source of `FLASH0.ARK` is ARK-4 commit `7c03c3735503dc3fad999f4687b890fefef6467d` plus the patch.
- [psp-wpa2first](https://github.com/kubukoz/psp-wpa2first) by kubukoz (Apache-2.0), for the WPA2 fix.
- [psp-iphone-hotspot](https://github.com/ArnayG/psp-iphone-hotspot) by ArnayG (MIT), for the 802.11g fix.

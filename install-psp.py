#!/usr/bin/env python3
"""Install the built PSP app and pair it with the local Mac receiver (LAN + Cloudflare Tunnel)."""

import argparse
import ipaddress
import os
from pathlib import Path
import re
import secrets
import subprocess
import tempfile


def local_address():
    route = subprocess.check_output(["route", "-n", "get", "default"], text=True)
    interface = re.search(r"^\s*interface: (\S+)$", route, re.MULTILINE)
    if not interface:
        raise SystemExit("Passa --host con l'indirizzo IPv4 locale del Mac.")
    address = subprocess.check_output(["ipconfig", "getifaddr", interface[1]], text=True)
    return ipaddress.IPv4Address(address.strip())


def replace_contents(path, data):
    temp = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
    staged = Path(temp.name)
    try:
        with temp:
            temp.write(data)
            temp.flush()
            os.fsync(temp.fileno())
        if staged.read_bytes() != data:
            raise OSError(f"Verifica fallita: {path}")
        os.replace(staged, path)
    finally:
        staged.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("volume", type=Path)
    parser.add_argument("--host", type=ipaddress.IPv4Address)
    parser.add_argument("--tunnel", default=None, help="Hostname pubblico Cloudflare Tunnel (es. psp.example.com)")
    parser.add_argument("--mode", choices=["auto", "tunnel", "lan"], default="auto")
    args = parser.parse_args()
    volume = args.volume.resolve()
    games = volume / "PSP" / "GAME"
    if not volume.is_mount() or not games.is_dir() or not (volume / "PSP/SYSTEM").is_dir():
        parser.error("Seleziona il volume PSP montato, con le cartelle PSP/GAME e PSP/SYSTEM.")
    binary = Path(__file__).resolve().parent / "psp/EBOOT.PBP"
    if not binary.is_file() or binary.read_bytes()[:4] != b"\0PBP":
        parser.error("Compila prima psp/EBOOT.PBP con PSPSDK.")

    host = args.host or local_address()
    config = Path.home() / "Library/Application Support/PSP Go Remote/remote.cfg"
    config.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    existing = config.read_text().splitlines() if config.exists() else [f"key={secrets.token_hex(32)}"]
    if sum(bool(re.fullmatch(r"key=[0-9a-fA-F]{32}([0-9a-fA-F]{32})?", line)) for line in existing) != 1:
        parser.error("Controlla la chiave di abbinamento nel file remote.cfg del Mac.")
    # 256-bit pre-shared key: 128-bit security even against Grover's quantum search
    existing = [f"key={secrets.token_hex(32)}" if re.fullmatch(r"key=[0-9a-fA-F]{32}", line) else line for line in existing]

    existing_tunnel = next((line.split("=", 1)[1].strip() for line in existing if line.startswith("tunnel=")), "")
    tunnel = args.tunnel if args.tunnel is not None else existing_tunnel
    preserved = [
        line for line in existing
        if not line.startswith(("host=", "tunnel=", "mode="))
    ]
    out_lines = [f"host={host}"]
    if tunnel:
        out_lines.append(f"tunnel={tunnel}")
    out_lines.append(f"mode={args.mode}")
    out_lines.extend(preserved)
    settings = "\n".join(out_lines) + "\n"

    destination = games / "PSPGOREMOTE"
    if destination.is_dir() and any(destination.iterdir()) and not (destination / "remote.cfg").is_file():
        parser.error(f"La cartella {destination} esiste già e non è riconoscibile.")
    destination.mkdir(exist_ok=True)
    replace_contents(config, settings.encode())
    replace_contents(destination / "remote.cfg", config.read_bytes())
    replace_contents(destination / "EBOOT.PBP", binary.read_bytes())
    bridge = binary.parent / "slidebridge/slidebridge.prx"
    if bridge.is_file():
        replace_contents(destination / "slidebridge.prx", bridge.read_bytes())

    subprocess.run(["dot_clean", "-m", str(games)], check=False)
    for dotfile in games.rglob("._*"):
        dotfile.unlink(missing_ok=True)

    summary = "LAN: ***" + (" · Tunnel: ***" if tunnel else "") + f" · mode={args.mode}"
    print(f"Installazione verificata in {destination}. {summary}")


if __name__ == "__main__":
    main()

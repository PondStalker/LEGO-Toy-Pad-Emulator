# LEGO Toy Pad Emulator
by PondStalker

**For help with any questions, issues, or if you have any ideas, join https://discord.gg/TZqhupXxmF**

Play LEGO Dimensions on a PS4 without the toy pad. Pick any character, vehicle or gadget on your PC and it shows up in the game. Vehicle upgrades save too. Only works on PS4 with GoldHEN for now.

Only get it from github.com/PondStalker, the release page has fingerprints if you wanna check your download.

## What do I need?
- A jailbroken PS4 with GoldHEN
- LEGO Dimensions **CUSA01176 version 01.24**. Other regions or versions won't work, the plugin just does nothing there
- A Windows 10 or 11 PC on the same network. Nothing else to install

## How do I set it up?
1. Turn on GoldHEN and its FTP server on the PS4, game closed
2. Copy `plugin/legopad.prx` to `/data/GoldHEN/plugins/` with any FTP program, like FileZilla
3. Add this at the end of `/data/GoldHEN/plugins.ini`, keep what's already in there

```
[CUSA01176]
/data/GoldHEN/plugins/legopad.prx
```

4. Make sure plugins are on in the GoldHEN settings
5. Unzip everything first, then open `LEGO Toy Pad.exe` and hit Find my PS4, or type in its IP (Settings > Network > View Connection Status) and port 2121. Keep the exe in the same folder as `parts`
6. Start the game, once it says Toy pad is awake you're good

## Wanna use your real toy pad?
Plug it in and restart the game. The plugin stays off while it's plugged in.

## What do the colors mean?
Green = good, red = empty or the game didn't take it, yellow = not connected. The bar in each slot is the color the game shows on the pad.

## What's in the dumps folder?
The whole LEGO Dimensions NFC pack from skylandersNFC, sorted by type and world. `dumps/list.csv` lists them all if you wanna search it. The app makes its own so it doesn't need them.

## Game crashes right after starting?
The next start waits longer by itself, after that it's back to normal.

## Nothing happens?
Check the game version, the plugins.ini lines, that plugins are on in GoldHEN and that no real toy pad is plugged in.

## How do I remove it?
Take those 2 lines out of plugins.ini. Your toys stay on the PS4 in `/data/legopad` till you delete them.

## Don't trust the exe?
All the code is in `source` on the GitHub page. Run `source/app/legopad.py` with Python, or build the exe yourself with `pip install pyinstaller pywebview` then `pyinstaller --windowed --add-data "ui;ui" --add-data "toys.json;." legopad.py`.

No game files in here. Not made by or connected to LEGO, WB, TT Games or Sony.

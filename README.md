# LEGO Toy Pad Emulator
by PondStalker

**For help with any questions, issues, or if you have any ideas, join https://discord.gg/TZqhupXxmF**

**Make sure you only get it from [this link](https://github.com/PondStalker/LEGO-Toy-Pad-Emulator), anywhere else could be fake and/or a copy.**

Play LEGO Dimensions on a PS4 without the toy pad. Pick any character, vehicle or gadget on your PC and it shows up in the game. Vehicle upgrades save too. Only works on PS4 with GoldHEN for now.

## What do I need?
- A jailbroken PS4 with GoldHEN
- LEGO Dimensions **CUSA01176 version 01.24**, other regions or versions won't work
- A Windows 10 or 11 PC on the same network

## How do I set it up?
1. Download the zip from [Releases](https://github.com/PondStalker/LEGO-Toy-Pad-Emulator/releases/latest) and unzip everything, keep it all in the same folder
2. Turn on GoldHEN and its FTP server on the PS4, game closed
3. Copy `plugin/legopad.prx` to `/data/GoldHEN/plugins/` with any FTP program, like FileZilla
4. Add this at the end of `/data/GoldHEN/plugins.ini`, keep what's already in there
   ```
   [CUSA01176]
   /data/GoldHEN/plugins/legopad.prx
   ```
5. Make sure plugins are on in the GoldHEN settings
6. Open `LEGO Toy Pad.exe` and hit Find my PS4, or type in its IP (Settings > Network > View Connection Status) and port 2121
7. Start the game, once it says Toy pad is awake you're good

## Something not working?
- **Nothing happens:** Check the game version, the plugins.ini lines, that plugins are on in GoldHEN and that no real toy pad is plugged in.
- **Game crashes right after starting:** The next start waits longer by itself, after that it's back to normal.

## Good to know
- **Colors:** Green = good, red = empty or the game didn't take it, yellow = not connected. The bar in each slot is the color the game shows on the pad.
- **Real toy pad:** Plug it in and restart the game. The plugin stays off while it's plugged in.
- **Dumps folder:** The whole LEGO Dimensions NFC pack from skylandersNFC. The app makes its own so it doesn't need them.

## How do I remove it?
Take those 2 lines out of plugins.ini. Your toys stay on the PS4 in `/data/legopad` till you delete them.

---
All the code is in `source` on the GitHub page. No game files in here. Not made by or connected to LEGO, WB, TT Games or Sony.

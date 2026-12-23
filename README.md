> 🇧🇷 Português (BR): [README.pt-BR.md](README.pt-BR.md)

# Link's Awakening DX — Miyoo Mini Remake Utility

A native utility and engine for the **Miyoo Mini / Miyoo Mini Plus (OnionOS)** that turns your own copy of *The Legend of Zelda: Link's Awakening DX* (`.gbc` or `.zip`, **any language**) into a playable experience with **Switch-remake-style controls**, a **custom integrated 5-slot HUD**, **locked 60 FPS**, **clean 48 kHz CGB audio**, **60 FPS overlays** and **auto-save on power-off**.

Built on top of [sp00nznet/linksawakening-portable](https://github.com/sp00nznet/linksawakening-portable) and [gb-recompiled](https://github.com/arcanite24/gb-recompiled).

> **No original assets included.** This repository and its release packages contain **no ROM data, graphics, music, text or saves from Nintendo**. On first launch, an on-device **setup wizard** asks for the path to your ROM (`.gbc` or `.zip`) and whether you want to import existing saves.

---

## Features

### 1. On-device setup wizard (no PC needed)
Runs on first launch from the OnionOS **Ports** tab (or any time via `MENU -> CHANGE ROM / WIZARD`):

1. **ROM selection (`.gbc` or `.zip`)**
   - Auto-scans `/mnt/SDCARD/Roms/GBC`, `/mnt/SDCARD/Roms/GB` and local folders for Link's Awakening DX, including `.zip` files (decompressed in memory by a built-in DEFLATE decoder).
   - Includes a full **SD card folder browser** driven by the D-pad.
   - Validates the header, detects the ROM **language and revision**, and installs a local copy (`game_rom.gbc`) with atomic `fsync()` writes. Your original ROM folder is never touched.
   - Rejects the 1993 monochrome version and *Oracle of Ages/Seasons* with a clear message.
2. **Optional save import (`.srm` / `.sav`)**
   - Detects saves from Gambatte, SameBoy, mGBA, TGB Dual and RetroArch (`/mnt/SDCARD/Saves/CurrentProfile/saves/...`), or lets you browse to any file.
   - Import **all slots (1–3)** or copy **file slot X → cartridge slot Y**.

### 2. Works with every ROM language
The game language comes entirely from the ROM you choose. WRAM addresses, SRAM slot layout (`0x0100`, `0x04AD`, `0x085A`) and the status bar tiles are identical across regions (checked against [zladx/LADX-Disassembly](https://github.com/zladx/LADX-Disassembly)).
Tested: **Portuguese (PT-BR fan translation)**, **English** (v1.0–v1.2), **French**, **German**, **Spanish**, **Japanese**.

### 3. Switch-remake-style controls (0 ms, direct `/dev/input/event0`)

| Miyoo button | Action |
|---|---|
| **A** | Interact / talk / lift pots and rocks (Power Bracelet is automatic) / open chests |
| **B** | Dedicated **sword** (no item slot needed) |
| **Y** | Item in **slot Y** (assign by pressing **Y** in the inventory) |
| **X** | Item in **slot X** (assign by pressing **X** in the inventory) |
| **R1 / R2** | Dedicated **shield** |
| **L1 / L2** | **Pegasus Boots**: hold to dash with the sword out; **L + X/Y** jumps while dashing with Roc's Feather |
| **START** | Clean inventory (sword, shield, bracelet and boots are hidden from the grid) |
| **SELECT** | Map |
| **MENU (center)** | Quick menu |

### 4. Uniform 5-card HUD
Replaces the original `B[ ] A[ ]` area with five identical cards (`Y`, `X`, `B`, `R`, `L`) drawn in the live CGB palette, so it follows fades and inventory scrolling. Rupees and hearts stay untouched. Includes 2-digit ammo counters (bombs, bow, magic powder) and a highlight when a button is pressed.

### 5. Quick menu, auto-save and overlays
- **Save/Load state** (`AUTO` + `SLOT 1..4`): full CPU + PPU + APU snapshot, written atomically (`fsync`) to protect against FAT32 corruption.
- **Settings**:
  - **Auto-save on power-off** (`ON/OFF`): saves state + SRAM on the `POWER` key, on `SIGTERM` from OnionOS, and on quit.
  - **Auto-resume on launch** (`ON/OFF`).
  - **Overlay selector**: built-in LCD grid / scanlines, PNGs from `overlays/`, and auto-discovered RetroArch GBC overlays. A branchless, L1-cached compositor keeps them at 60 FPS.
- **Import save from file**: any `.sav` / `.srm` (file slot `1..3` or all → cartridge slot `1..3`) or `.bin` save state, at any time.

---

## Installation (Miyoo Mini / Mini Plus, OnionOS)

1. Download **`LADX-Miyoo-Remake-OnionOS.zip`** from the [Releases](https://github.com/juniorlob/ladx-miyoo-remake/releases) page.
2. Extract the **`Roms`** folder to the root of your microSD card.
3. On the console, open the **Ports** tab (refresh / import ports if needed) and launch **Link's Awakening DX Remake**.
4. Follow the two wizard screens: pick your ROM, then choose whether to import saves.

---

## Building from source

### Desktop (Linux / WSL / macOS / MSYS2)
Requires SDL2 only (PNG and ZIP decoding are built in).
```bash
bash scripts/build_desktop.sh
./build-desktop/ladx --setup
```

### Cross-compile for Miyoo Mini / Mini Plus (ARM Cortex-A7 + NEON)
```bash
export MIYOO_TOOLCHAIN=/path/to/miyoomini-toolchain
export MIYOO_SDL2_INCLUDE=/path/to/SDL2/include
export MIYOO_SDL2_LIB=/path/to/miyoo-sdl2/lib
bash scripts/build_miyoo.sh
```
The clean release package is written to `dist/LADX-Miyoo-Remake-OnionOS.zip` (no ROM, no saves).

### Multi-language test suite
```bash
python3 tests/test_multilang.py
```
It synthesizes homebrew test ROMs (no Nintendo data) for each language, in `.gbc` and `.zip`, and checks language detection, ROM install and 3-slot save import. If you set `LADX_REAL_ROM` / `LADX_REAL_SRM`, it also boots your real ROM, checks the HUD and tests auto-save/auto-resume.

---

## Credits

See [CREDITS.md](CREDITS.md):
- [sp00nznet/linksawakening-portable](https://github.com/sp00nznet/linksawakening-portable) and [sp00nznet/gb-recompiled](https://github.com/sp00nznet/gb-recompiled) by **sp00nz**
- [arcanite24/gb-recompiled](https://github.com/arcanite24/gb-recompiled) by **arcanite24**
- [zladx/LADX-Disassembly](https://github.com/zladx/LADX-Disassembly) contributors
- [LIJI32/SameBoy](https://github.com/LIJI32/SameBoy) by **LIJI32**
- The **OnionOS** and **Miyoo Mini** communities

## License

[MIT](LICENSE). *The Legend of Zelda: Link's Awakening DX* belongs to Nintendo Co., Ltd. No code or assets from the original game are part of this repository. You must supply your own legally obtained copy.

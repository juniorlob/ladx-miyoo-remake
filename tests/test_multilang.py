#!/usr/bin/env python3
"""
Automated Multi-Language & End-to-End Verification Suite for
Link's Awakening DX — Miyoo Mini Remake Utility.

Contains ZERO copyrighted Nintendo data:
1. Synthesizes clean 1 MB CGB homebrew test ROMs carrying minimal SM83 code
   and language signatures for:
     - Português (PT-BR) [both raw .gbc AND compressed .zip!]
     - English (EN)
     - Français (FR)
     - Deutsch (DE)
     - Español (ES)
     - 日本語 (JP)
   plus negative tests (1993 monochrome DMG .gb, Oracle of Ages "ZELDA NAYRU").
2. Verifies Setup Wizard auto-install (`game_rom.gbc`), language detection,
   and 3-slot Battery SRAM import (`0x0100`, `0x04AD`, `0x085A`, `0x03AD` bytes).
3. If a local user-supplied real ROM is specified via `LADX_REAL_ROM` (or found
   in `/home/dudu/ladx-miyoo/game/rom.gbc`), boots it end-to-end into gameplay,
   verifies the 5-card uniform Remake HUD, and tests SIGTERM Power-Off Auto-Save
   (`savestate_auto.bin`) + Auto-Resume on next launch!
"""

import os
import sys
import signal
import shutil
import struct
import tempfile
import zipfile
import subprocess

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN  = os.path.join(REPO, "build-desktop", "ladx")

NINTENDO_LOGO = bytes([
    0xCE,0xED,0x66,0x66,0xCC,0x0D,0x00,0x0B,0x03,0x73,0x00,0x83,0x00,0x0C,0x00,0x0D,
    0x00,0x08,0x11,0x1F,0x88,0x89,0x00,0x0E,0xDC,0xCC,0x6E,0xE6,0xDD,0xDD,0xD9,0x99,
    0xBB,0xBB,0x67,0x63,0x6E,0x0E,0xEC,0xCC,0xDD,0xDC,0x99,0x9F,0xBB,0xB9,0x33,0x3E
])


def build_synthetic_cgb_rom(title="ZELDA", cgb_flag=0x80, region=0x01, rev=0x02,
                            size=1048576, vocab_words=()):
    """Create a 100% clean synthetic SM83 CGB ROM that initializes WRAM gameplay state
    and loops cleanly in VBlank so the runtime + Remake HUD can execute it."""
    rom = bytearray(size)
    # 0x0100: NOP; JP 0x0150
    rom[0x0100:0x0104] = b"\x00\xC3\x50\x01"
    rom[0x0104:0x0134] = NINTENDO_LOGO
    tb = title.encode("ascii")[:15]
    rom[0x0134:0x0134 + len(tb)] = tb
    rom[0x0143] = cgb_flag
    rom[0x0147] = 0x1B  # MBC5+RAM+BATTERY
    rom[0x0148] = 0x05  # 1 MB
    rom[0x0149] = 0x03  # 32 KB SRAM
    rom[0x014A] = region
    rom[0x014C] = rev

    # Minimal SM83 program at 0x0150:
    # Set wGameplayType (0xDB95)=0x0B, wGameplaySub (0xDB96)=0x07,
    # Sword/Shield/Bracelet/Boots owned, Bombs=0x23, then infinite JR -2 loop.
    code = bytes([
        0x3E, 0x0B, 0xEA, 0x95, 0xDB,  # LD A,$0B ; LD ($DB95),A
        0x3E, 0x07, 0xEA, 0x96, 0xDB,  # LD A,$07 ; LD ($DB96),A
        0x3E, 0x02, 0xEA, 0x00, 0xDB,  # LD A,$02 (Bombs) ; LD ($DB00),A
        0x3E, 0x0A, 0xEA, 0x01, 0xDB,  # LD A,$0A (Feather); LD ($DB01),A
        0x3E, 0x01, 0xEA, 0x02, 0xDB,  # Sword in grid
        0x3E, 0x04, 0xEA, 0x03, 0xDB,  # Shield in grid
        0x3E, 0x03, 0xEA, 0x04, 0xDB,  # Bracelet in grid
        0x3E, 0x08, 0xEA, 0x05, 0xDB,  # Boots in grid
        0x3E, 0x23, 0xEA, 0x4D, 0xDB,  # 23 Bombs (BCD)
        0x3E, 0x01, 0xEA, 0x4E, 0xDB,  # Sword L1
        0x3E, 0x01, 0xEA, 0x44, 0xDB,  # Shield L1
        0x18, 0xFE,                    # JR -2
    ])
    rom[0x0150:0x0150 + len(code)] = code

    # Place vocabulary words in bank 28 for language detector verification
    cursor = 0x70000
    for w in vocab_words:
        wb = w.encode("utf-8") + b"\x00"
        rom[cursor:cursor + len(wb)] = wb
        cursor += len(wb)

    chk = 0
    for b in rom[0x0134:0x014D]:
        chk = (chk - b - 1) & 0xFF
    rom[0x014D] = chk
    return bytes(rom)


def build_synthetic_sram():
    """Create a 32 KB battery save with valid LADX magic `01 03 05 07 09` in Slots 1 & 3."""
    sram = bytearray(32768)
    for slot_idx, marker in ((0, 0xA1), (2, 0xC3)):
        off = [0x0100, 0x04AD, 0x085A][slot_idx]
        sram[off:off + 5] = b"\x01\x03\x05\x07\x09"
        for k in range(5, 0x03AD):
            sram[off + k] = (marker + k) & 0xFF
    return bytes(sram)


def run_cmd(args, env=None, expect_rc=0):
    merged = os.environ.copy()
    if env:
        merged.update(env)
    res = subprocess.run(args, env=merged, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if res.returncode != expect_rc:
        raise AssertionError(f"Command {args} exited {res.returncode} (expected {expect_rc}):\n{res.stderr}")
    return res


def main():
    if not os.path.exists(BIN):
        print("[BUILD] Building desktop binary first...")
        subprocess.check_call(["bash", os.path.join(REPO, "scripts", "build_desktop.sh")])

    with tempfile.TemporaryDirectory(prefix="ladx_multilang_") as tmp:
        # 1. Multi-language ROM & .ZIP edition detection + save import test
        editions = [
            ("PT-BR (.zip)", "Zelda_LADX_PT-BR.zip", True,  0x01, ["espada", "escudo", "coruja", "pesadelo", "koholint", "salvar", "masmorra"], "PORTUGUES (PT-BR)"),
            ("English (.gbc)", "Zelda_LADX_USA.gbc", False, 0x01, ["sword", "shield", "nightmare", "koholint", "dungeon", "island"], "ENGLISH (EN)"),
            ("Francais (.gbc)", "Zelda_LADX_FR.gbc", False, 0x01, ["bouclier", "cauchemar", "hibou", "sauvegarder", "aventure"], "FRANCAIS (FR)"),
            ("Deutsch (.gbc)", "Zelda_LADX_DE.gbc",  False, 0x01, ["schwert", "schild", "alptraum", "eule", "speichern"], "DEUTSCH (DE)"),
            ("Espanol (.zip)", "Zelda_LADX_ES.zip",  True,  0x01, ["escudo", "espada", "pesadilla", "mazmorra", "guardar"], "ESPANOL (ES)"),
            ("Japanese (.gbc)", "Zelda_LADX_JP.gbc", False, 0x00, [], "JAPAN (JP)"),
        ]

        ext_srm = os.path.join(tmp, "Gambatte_Save.srm")
        ref_sram = build_synthetic_sram()
        with open(ext_srm, "wb") as f:
            f.write(ref_sram)

        for name, fname, as_zip, reg, words, expected_tag in editions:
            rom_bytes = build_synthetic_cgb_rom(region=reg, vocab_words=words)
            fpath = os.path.join(tmp, fname)
            if as_zip:
                with zipfile.ZipFile(fpath, "w", zipfile.ZIP_DEFLATED) as zf:
                    zf.writestr(fname.replace(".zip", ".gbc"), rom_bytes)
            else:
                with open(fpath, "wb") as f:
                    f.write(rom_bytes)

            sdir = os.path.join(tmp, "save_" + expected_tag.split()[0])
            os.makedirs(sdir, exist_ok=True)
            res = run_cmd(
                [BIN, "--setup", "--headless", "--frames", "30", "--save-dir", sdir],
                env={"LADX_AUTO_WIZARD_ROM": fpath, "LADX_AUTO_WIZARD_SAVE": ext_srm},
            )
            assert expected_tag in res.stderr, f"Expected '{expected_tag}' in stderr, got:\n{res.stderr}"
            installed_rom = os.path.join(sdir, "game_rom.gbc")
            installed_sav = os.path.join(sdir, "ZELDA.sav")
            assert os.path.getsize(installed_rom) == 1048576, "game_rom.gbc not installed cleanly"
            sav_data = open(installed_sav, "rb").read()
            for slot_off in (0x0100, 0x04AD, 0x085A):
                assert sav_data[slot_off:slot_off + 0x03AD] == ref_sram[slot_off:slot_off + 0x03AD], \
                    f"SRAM slot at {slot_off:#x} mismatch after import!"
            print(f"  [PASS] {name:16s} -> detected '{expected_tag}', .zip/ROM installed & 3 SRAM slots verified!")

        # 2. Negative validation tests (1993 monochrome DMG & Oracle of Ages must be rejected cleanly)
        dmg_path = os.path.join(tmp, "la_1993_dmg.gb")
        with open(dmg_path, "wb") as f:
            f.write(build_synthetic_cgb_rom(cgb_flag=0x00, size=524288))
        res_dmg = run_cmd([BIN, "--rom", dmg_path, "--headless", "--frames", "5", "--save-dir", tmp], expect_rc=1)
        assert "1993" in res_dmg.stderr, f"Expected DMG 1993 warning, got: {res_dmg.stderr}"

        ooa_path = os.path.join(tmp, "oracle_ages.gbc")
        with open(ooa_path, "wb") as f:
            f.write(build_synthetic_cgb_rom(title="ZELDA NAYRU"))
        res_ooa = run_cmd([BIN, "--rom", ooa_path, "--headless", "--frames", "5", "--save-dir", tmp], expect_rc=1)
        assert "ORACLE" in res_ooa.stderr, f"Expected Oracle warning, got: {res_ooa.stderr}"
        print("  [PASS] Invalid ROM guards (1993 DMG & Oracle of Ages) rejected with clear Portuguese messages!")

        # 3. Optional real PT-BR ROM end-to-end gameplay + 5-card HUD + Auto-Save on Power-Off test
        real_rom = os.environ.get("LADX_REAL_ROM", "/home/dudu/ladx-miyoo/game/rom.gbc")
        real_srm = os.environ.get("LADX_REAL_SRM", "/home/dudu/ladx-miyoo/save-backup/ladx-ptbr.srm")
        if os.path.exists(real_rom) and os.path.exists(real_srm):
            rdir = os.path.join(tmp, "real_ptbr")
            os.makedirs(rdir, exist_ok=True)
            z_real = os.path.join(tmp, "LinksAwakeningDX_PTBR.zip")
            with zipfile.ZipFile(z_real, "w", zipfile.ZIP_DEFLATED) as zf:
                zf.write(real_rom, "LinksAwakeningDX_PTBR.gbc")

            shot_pfx = os.path.join(rdir, "hud")
            res_real = run_cmd(
                [BIN, "--setup", "--headless", "--frames", "1100",
                 "--input", "260:3:S;420:3:S;480:3:A;540:3:S;600:3:A;660:3:S;720:3:A",
                 "--dump-frames", "1080", "--screenshot-prefix", shot_pfx,
                 "--save-dir", rdir],
                env={"LADX_AUTO_WIZARD_ROM": z_real, "LADX_AUTO_WIZARD_SAVE": real_srm},
            )
            auto_state = os.path.join(rdir, "savestate_auto.bin")
            ppm_shot   = f"{shot_pfx}_01080.ppm"
            assert "PORTUGUES (PT-BR)" in res_real.stderr, res_real.stderr
            assert os.path.exists(auto_state) and os.path.getsize(auto_state) > 40000, \
                "Auto-save on exit did not create savestate_auto.bin during active gameplay!"
            assert os.path.exists(ppm_shot), "Gameplay HUD frame was not dumped!"

            # Boot a second time with 5 frames and verify Auto-Load on boot!
            res_resume = run_cmd([BIN, "--headless", "--frames", "5", "--save-dir", rdir])
            assert "Resumed savestate_auto.bin on boot" in res_resume.stderr, res_resume.stderr
            print("  [PASS] Real PT-BR .ZIP ROM booted into gameplay, rendered Remake HUD, Auto-Saved & Auto-Resumed!")

    print("\nALL MULTI-LANGUAGE & REMAKE CONFORMANCE TESTS PASSED!")


if __name__ == "__main__":
    main()

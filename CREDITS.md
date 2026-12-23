# Credits & Acknowledgments

This project contains **no code, graphics, audio, text or other assets from the original ROM** (*The Legend of Zelda: Link's Awakening DX*). It exists thanks to the open work of the following projects and authors:

## Core upstream projects

1. **[sp00nznet/linksawakening-portable](https://github.com/sp00nznet/linksawakening-portable) / [sp00nznet/LinksAwakening](https://github.com/sp00nznet/LinksAwakening)** by **sp00nz** (MIT)
   - Static recompilation / port of Link's Awakening DX to C. Direct basis for the runtime architecture, audio/video integration and input hooks.

2. **[sp00nznet/gb-recompiled](https://github.com/sp00nznet/gb-recompiled) and [arcanite24/gb-recompiled](https://github.com/arcanite24/gb-recompiled)** by **arcanite24** and **sp00nz** (MIT)
   - The Game Boy Color C runtime (`gbrt`: MBC5 bus, CGB PPU with HDMA and double speed, RTC, SM83 core), adapted here to run any `.gbc` / `.zip` ROM dynamically on the Miyoo Mini without generated ROM code.

3. **[zladx/LADX-Disassembly](https://github.com/zladx/LADX-Disassembly)** contributors
   - WRAM memory map, SRAM slot layout and cross-region/language verification (USA/Europe, France, Germany, Japan).

4. **[LIJI32/SameBoy](https://github.com/LIJI32/SameBoy)** by **Lior Halphon (LIJI32)** (MIT)
   - Game Boy Color hardware accuracy reference (CGB speed-switch timing, post-bootrom registers, bipolar APU DAC behavior).

5. **[OnionUI/Onion](https://github.com/OnionUI/Onion)** and the Miyoo Mini / steward-fu community
   - OnionOS Ports (`launch_standalone.sh`), the ARM Cortex-A7 toolchain, and the `mmiyoo` SDL2 build.

## Legal notice

*The Legend of Zelda: Link's Awakening DX* is a trademark and intellectual property of **Nintendo Co., Ltd.** This project is not affiliated with, endorsed by or sponsored by Nintendo. No ROM data, ROM-derived sprites or proprietary saves are distributed in this repository or its releases. You must provide your own legally obtained copy.

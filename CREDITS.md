# Créditos e Agradecimentos / Credits & Acknowledgments

Este projeto **não contém nenhum código, gráfico, som, texto ou asset da ROM original** (*The Legend of Zelda: Link's Awakening DX*). Ele existe graças ao trabalho aberto e brilhante dos seguintes projetos e autores:

---

## Projetos Base / Core Upstream Projects

1. **[sp00nznet/linksawakening-portable](https://github.com/sp00nznet/linksawakening-portable) / [sp00nznet/LinksAwakening](https://github.com/sp00nznet/LinksAwakening)** — por **sp00nz** (Licença MIT)
   - Projeto de recompilação estática e portabilidade de *Link's Awakening DX* em C, que serviu de base direta para a arquitetura do runtime, integração de áudio/vídeo e ganchos de input.

2. **[sp00nznet/gb-recompiled](https://github.com/sp00nznet/gb-recompiled) & [arcanite24/gb-recompiled](https://github.com/arcanite24/gb-recompiled)** — por **arcanite24** e **sp00nz** (Licença MIT)
   - Runtime Game Boy Color em C (`gbrt`: barramento MBC5, PPU CGB com HDMA e double-speed, RTC e núcleo SM83), adaptado neste projeto para execução dinâmica de qualquer ROM `.gbc` / `.zip` diretamente no Miyoo Mini / Miyoo Mini Plus sem exigir compilador ou código gerado da ROM.

3. **[zladx/LADX-Disassembly](https://github.com/zladx/LADX-Disassembly)** — pelos contribuidores do **zladx**
   - Documentação completa do mapa de memória WRAM (`wram.asm`), estrutura dos slots de SRAM (`sram.asm`) e verificação de compatibilidade entre todas as revisões e idiomas (`USA/Europe v1.0–v1.2`, `France`, `Germany`, `Japan`, além de traduções de fãs como `PT-BR`).

4. **[LIJI32/SameBoy](https://github.com/LIJI32/SameBoy)** — por **Lior Halphon (LIJI32)** (Licença MIT)
   - Referência de precisão de hardware Game Boy Color (timing de speed-switch CGB, registradores pós-bootrom e comportamento de APU DAC bipolar).

5. **[OnionUI/Onion](https://github.com/OnionUI/Onion) & Comunidade Miyoo Mini / steward-fu**
   - Ecossistema OnionOS Ports (`launch_standalone.sh`), toolchain ARM Cortex-A7 (`arm-linux-gnueabihf`), bibliotecas `SDL2` (`mmiyoo`), `libpng16` e `zlib`.

---

## Aviso Legal / Legal Notice

*The Legend of Zelda: Link's Awakening DX* é marca registrada e propriedade intelectual da **Nintendo Co., Ltd.** Este projeto não é afiliado, endossado ou patrocinado pela Nintendo. Nenhum dado de ROM, sprite extraído da ROM ou save com conteúdo proprietário é distribuído neste repositório ou em seus lançamentos — o usuário deve fornecer sua própria cópia obtida legalmente.

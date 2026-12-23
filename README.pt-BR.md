> 🇬🇧 English: [README.md](README.md)

# Link's Awakening DX — Miyoo Mini Remake Utility

Utilitário e motor nativo para **Miyoo Mini / Miyoo Mini Plus (OnionOS)** — baseado em [sp00nznet/linksawakening-portable](https://github.com/sp00nznet/linksawakening-portable) e [gb-recompiled](https://github.com/arcanite24/gb-recompiled) — que transforma sua própria ROM original de *The Legend of Zelda: Link's Awakening DX* (`.gbc` ou `.zip`, **em qualquer idioma**) em uma experiência com **usabilidade estilo Remake de Nintendo Switch**, **HUD própria integrada de 5 slots uniformes**, **60 FPS cravados**, **áudio CGB 48 kHz limpo**, **overlays a 60 FPS** e **Auto-Save ao desligar**.

> **Zero assets originais inclusos:** Este repositório e seus pacotes de release **não contêm nenhum byte de ROM, gráfico, música, texto ou save da Nintendo**. Tudo funciona diretamente no próprio Miyoo Mini: na primeira abertura, um **Assistente Gráfico no console** pergunta o caminho da sua ROM (`.gbc` ou `.zip`) e se você deseja importar seus saves existentes!

---

## Principais Recursos

### 1. Assistente Gráfico Direto no Miyoo Mini (Sem PC!)
Ao abrir pela primeira vez na aba **Ports** do OnionOS (ou a qualquer momento em `MENU -> TROCAR ROM / ASSISTENTE`):
1. **Seleção da ROM (`.gbc` ou `.zip`)**:
   - Busca automaticamente ROMs de *Link's Awakening DX* em `/mnt/SDCARD/Roms/GBC`, `/mnt/SDCARD/Roms/GB` e pastas locais — **inclusive compactadas em `.zip`** (descompactação nativa em memória via `zlib`).
   - Inclui um **Navegador de Pastas do SD Card** completo controlado pelo D-Pad para escolher qualquer caminho manualmente.
   - Valida o cabeçalho CGB DX, identifica automaticamente o **idioma e revisão da ROM** e instala uma cópia local (`game_rom.gbc`) com `fsync()` atômico sem alterar sua pasta de ROMs original.
2. **Importação Opcional de Saves (`.srm` / `.sav`)**:
   - Pergunta se você quer importar seus saves já existentes do console.
   - Detecta automaticamente saves do **Gambatte, SameBoy, mGBA, TGB Dual e RetroArch** (`/mnt/SDCARD/Saves/CurrentProfile/saves/...`), além de permitir escolher qualquer arquivo `.sav` / `.srm` manualmente e mapear **Todos os Slots (1–3)** ou copiar **Slot X do arquivo → Slot Y do cartucho**!

### 2. Compatível com Todos os Idiomas da ROM
O idioma do jogo vem 100% da ROM que você escolher. Mapa de memória WRAM, slots de SRAM (`0x0100`, `0x04AD`, `0x085A`) e detecção da barra de HUD foram verificados em todas as versões:
- **Português (PT-BR)** *(traduções de fãs)*
- **English (USA / Europe)** — `Rev 0 (v1.0)`, `Rev 1 (v1.1)`, `Rev 2 (v1.2)`
- **Français (France / Canada)** — Oficial DX
- **Deutsch (Germany)** — Oficial DX
- **Español / Italiano** *(traduções de fãs)*
- **日本語 (Japan)** — Oficial DX (`v1.0`, `v1.1`, `v1.2`)

### 3. Controles Estilo Nintendo Switch Remake (0 ms via `/dev/input/event0`)
Leitura direta via `evdev` no hardware do Miyoo Mini / Mini Plus (sem lag e sem travamento de botões simultâneos):

| Botão Miyoo Mini | Ação no Jogo (Estilo Switch Remake) |
|---|---|
| **A** | Interagir / Falar / Levantar vasos e pedras (*Power Bracelet* automático!) / Abrir baús |
| **B** | **Espada** dedicada (sempre pronta quando obtida, sem ocupar slot!) |
| **Y** | Item equipado no **Slot Y** (atribuído apertando **Y** direto no inventário) |
| **X** | Item equipado no **Slot X** (atribuído apertando **X** direto no inventário) |
| **R1 / R2** | **Escudo** dedicado (segurar levanta o escudo imediatamente) |
| **L1 / L2** | **Botas de Pégaso** (*segurar para correr com a espada apontada à frente*; **L + X/Y** salta correndo com a Pena de Roc!) |
| **START** | Inventário limpo (Espada, Escudo, Bracelete e Botas ficam ocultos da grade para sobrar espaço para itens secundários) |
| **SELECT** | Mapa da Ilha Koholint |
| **MENU (Central)** | **Menu Rápido** (Save/Load States, Importar Save para Slot, Configurações, Auto-Save, Overlays e Sair) |

### 4. Nova HUD Uniforme de 5 Armas (Integrada em Pixel Art CGB)
Substitui a HUD original (`B[ ] A[ ]`) por **5 cards idênticos e alinhados (`12x16` com aba `5x7`)** renderizados diretamente na paleta viva do Game Boy Color (acompanhando transições, fades e rolagem suave do inventário), preservando as Rúpias e Corações originais intactos:
- **`Y`** (item secundário + contador de munição de 2 dígitos para Bombas, Arco e Pó Mágico)
- **`X`** (item secundário + contador de munição)
- **`B`** (Espada Nv.1 / Nv.2)
- **`R`** (Escudo Nv.1 / Espelho Nv.2)
- **`L`** (Botas de Pégaso)
- Destaque visual dourado em tempo real ao pressionar cada botão!

### 5. Menu Rápido (`MENU`), Auto-Save ao Desligar e Overlays a 60 FPS
- **Salvar / Carregar Estado** (`SLOT 1..4` + `AUTO`) com snapshot completo de CPU + PPU + APU e gravação atômica (`fsync`) contra corrupção em FAT32.
- **Submenu `CONFIGURACOES`**:
  - Switch **`AUTO-SAVE AO DESLIGAR` (`ON / OFF`)**: salva automaticamente estado + SRAM ao pressionar o botão físico `POWER`, ao receber `SIGTERM` do OnionOS ou ao sair do jogo.
  - Switch **`AUTO-CARREGAR AO ABRIR` (`ON / OFF`)**: retoma instantaneamente de onde você parou ao ligar o console.
  - Seletor de **Overlays a 60 FPS cravados** (compositor branchless em cache L1 + burst DMA para `/dev/fb0`, incluindo grades LCD GBC integradas, PNGs em `overlays/` e descoberta automática dos overlays GBC do RetroArch no OnionOS).
- **Submenu `IMPORTAR SAVE DE ARQUIVO`**: importa qualquer `.sav` / `.srm` (escolhendo slot de origem `1..3` ou `TODOS` → slot de destino `1..3` do cartucho) ou `.bin` de save state a qualquer momento.

---

## Como Instalar no Miyoo Mini / Miyoo Mini Plus (OnionOS)

1. Baixe o pacote **`LADX-Miyoo-Remake-OnionOS.zip`** na aba **Releases** (ou gere localmente com `bash scripts/build_miyoo.sh`).
2. Extraia a pasta **`Roms`** para a raiz do cartão MicroSD do seu Miyoo Mini / Mini Plus.
3. No console, vá na aba **Ports** (se necessário, pressione `MENU -> Refresh Roms` ou `Import ports`) e abra **Link's Awakening DX Remake**.
4. Siga as duas telas do assistente no próprio console:
   - Escolha sua ROM `.gbc` ou `.zip` (em Português, Inglês, Francês, Alemão, Espanhol ou Japonês);
   - Escolha se deseja importar seus saves atuais. Bom jogo!

---

## Compilando do Código-Fonte

### Desktop (Linux / WSL / macOS / MSYS2)
```bash
bash scripts/build_desktop.sh
./build-desktop/ladx --setup
```

### Cross-Compile para Miyoo Mini / Mini Plus (ARM Cortex-A7 + NEON)
Requer `arm-linux-gnueabihf-gcc` / `g++` com `SDL2`, `libpng16` e `zlib`:
```bash
export MIYOO_TOOLCHAIN=/caminho/para/miyoomini-toolchain
export MIYOO_SDL2_INCLUDE=/caminho/para/SDL2/include
export MIYOO_SDL2_LIB=/caminho/para/miyoo-sdl2/lib
bash scripts/build_miyoo.sh
```
O pacote limpo pronto para o cartão SD será gerado em `dist/LADX-Miyoo-Remake-OnionOS.zip` (sem nenhuma ROM ou save proprietário).

### Rodando a Suíte de Testes Multi-Idiomas
```bash
python3 tests/test_multilang.py
```

---

## Créditos

Consulte [CREDITS.md](CREDITS.md) para detalhes completos:
- **[sp00nznet/linksawakening-portable](https://github.com/sp00nznet/linksawakening-portable)** & **[sp00nznet/gb-recompiled](https://github.com/sp00nznet/gb-recompiled)** por **sp00nz**
- **[arcanite24/gb-recompiled](https://github.com/arcanite24/gb-recompiled)** por **arcanite24**
- **[zladx/LADX-Disassembly](https://github.com/zladx/LADX-Disassembly)** pelos contribuidores do projeto **zladx**
- **[LIJI32/SameBoy](https://github.com/LIJI32/SameBoy)** por **LIJI32**
- Comunidade **OnionOS** & **Miyoo Mini**

## Licença

Distribuído sob a licença **[MIT](LICENSE)**. *The Legend of Zelda: Link's Awakening DX* pertence à Nintendo Co., Ltd.; nenhum código ou asset do jogo original faz parte deste repositório.

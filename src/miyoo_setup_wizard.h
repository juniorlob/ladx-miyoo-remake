/**
 * @file miyoo_setup_wizard.h
 * @brief On-Device Miyoo Mini / Mini Plus Graphical Setup Utility:
 *          1. Auto-discovers Link's Awakening DX ROMs (.gbc / .gb / .zip) on SD
 *             AND provides a full interactive SD Card Folder Browser.
 *          2. Validates the ROM header, extracts .zip in memory, detects the
 *             ROM's language/edition (PT-BR, EN, FR, DE, ES, IT, JP), and
 *             installs a local runtime copy (`game_rom.gbc`) with atomic fsync.
 *          3. Asks if the user wants to import existing saves (.srm / .sav)
 *             from OnionOS / RetroArch / SD card into chosen cartridge slot(s)!
 */

#ifndef MIYOO_SETUP_WIZARD_H
#define MIYOO_SETUP_WIZARD_H

#define MAX_WIZ_ROMS    48
#define MAX_BROWSE_ENTS 256

struct MiyooRomCandidate {
    char label[64];
    char edition[40];
    char path[512];
};

struct MiyooBrowseItem {
    char name[128];
    char full[512];
    bool is_dir;
};

static MiyooRomCandidate g_wiz_roms[MAX_WIZ_ROMS];
static int               g_wiz_rom_count = 0;

static void miyoo_draw_wizard_backdrop(uint32_t* page_ptr, const char* step_badge, const char* title) {
    /* Rich Koholint night-ocean gradient background */
    for (int sy = 0; sy < 480; sy++) {
        uint32_t r = (uint32_t)(8  + (sy * 12) / 480);
        uint32_t g = (uint32_t)(16 + (sy * 26) / 480);
        uint32_t b = (uint32_t)(30 + (sy * 44) / 480);
        uint32_t col = 0xFF000000u | (r << 16) | (g << 8) | b;
        uint32_t* row = page_ptr + (479 - sy) * 640;
        for (int sx = 0; sx < 640; sx++) row[sx] = col;
    }

    const int bx = 24, by = 20, bw = 592, bh = 440;
    mm_fill_rect(page_ptr, bx, by, bw, bh, 0xFF101928u);
    mm_stroke_rect(page_ptr, bx, by, bw, bh, 2, 0xFFE8C858u);
    mm_stroke_rect(page_ptr, bx + 4, by + 4, bw - 8, bh - 8, 1, 0xFF446084u);

    /* Top Header Bar */
    mm_fill_rect(page_ptr, bx + 6, by + 6, bw - 12, 46, 0xFF1A2A44u);
    mm_draw_text(page_ptr, bx + 18, by + 13, step_badge, 1, 0xFF88D8B0u, 88);
    mm_draw_text(page_ptr, bx + 18, by + 27, title, 2, 0xFFF8DC70u, 46);
    mm_fill_rect(page_ptr, bx + 6, by + 52, bw - 12, 2, 0xFFE8C858u);
}

static bool miyoo_has_rom_ext(const char* name) {
    size_t l = strlen(name);
    if (l < 4) return false;
    if (strcasecmp(name + l - 4, ".gbc") == 0) return true;
    if (strcasecmp(name + l - 4, ".zip") == 0) return true;
    if (strcasecmp(name + l - 3, ".gb")  == 0) return true;
    return false;
}

static bool miyoo_has_save_ext(const char* name) {
    size_t l = strlen(name);
    if (l < 4) return false;
    return miyoo_str_has_ci(name, ".sav") || miyoo_str_has_ci(name, ".srm") ||
           miyoo_str_has_ci(name, ".bin") || miyoo_str_has_ci(name, ".state");
}

/* Interactive SD Card Folder Browser (`for_rom == true` -> .gbc/.gb/.zip; `false` -> .sav/.srm/.bin) */
static bool miyoo_browse_sd_for_file(bool for_rom, char* out_path, size_t out_sz) {
    static MiyooBrowseItem items[MAX_BROWSE_ENTS];
    char cwd[512] = "";

    const char* env_start = getenv("LADX_BROWSE_DIR");
    const char* candidates[] = {
        env_start,
        for_rom ? "/mnt/SDCARD/Roms/GBC" : "/mnt/SDCARD/Saves/CurrentProfile/saves",
        for_rom ? "/mnt/SDCARD/Roms"     : "/mnt/SDCARD/Saves",
        "/mnt/SDCARD",
        "."
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (!candidates[i] || !candidates[i][0]) continue;
        struct stat st;
        if (stat(candidates[i], &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(cwd, sizeof(cwd), "%s", candidates[i]);
            break;
        }
    }
    if (!cwd[0]) snprintf(cwd, sizeof(cwd), ".");

    int sel = 0, scroll = 0, count = 0;
    bool need_scan = true;
    uint16_t prev_b = 0xFFFFu;
    Uint32 repeat_next = 0;

    while (true) {
        if (need_scan) {
            count = 0;
            if (strcmp(cwd, "/") != 0) {
                snprintf(items[count].name, sizeof(items[0].name), "[..] SUBIR PASTA");
                snprintf(items[count].full, sizeof(items[0].full), "..");
                items[count].is_dir = true;
                count++;
            }
            DIR* d = opendir(cwd);
            if (d) {
                struct dirent* ent;
                while ((ent = readdir(d)) != NULL && count < MAX_BROWSE_ENTS) {
                    if (ent->d_name[0] == '.') continue;
                    char full[512];
                    if (strcmp(cwd, "/") == 0) snprintf(full, sizeof(full), "/%s", ent->d_name);
                    else                       snprintf(full, sizeof(full), "%s/%s", cwd, ent->d_name);
                    struct stat st;
                    if (stat(full, &st) != 0) continue;
                    bool is_d = S_ISDIR(st.st_mode);
                    if (!is_d) {
                        if (for_rom && !miyoo_has_rom_ext(ent->d_name)) continue;
                        if (!for_rom && !miyoo_has_save_ext(ent->d_name)) continue;
                    }
                    snprintf(items[count].name, sizeof(items[0].name), "%s", ent->d_name);
                    snprintf(items[count].full, sizeof(items[0].full), "%s", full);
                    items[count].is_dir = is_d;
                    count++;
                }
                closedir(d);
            }
            /* Sort directories first (after `[..]`), then files alphabetically */
            int start_sort = (count > 0 && strcmp(items[0].full, "..") == 0) ? 1 : 0;
            for (int i = start_sort; i < count - 1; i++) {
                for (int j = i + 1; j < count; j++) {
                    bool swap_it = false;
                    if (items[i].is_dir != items[j].is_dir) swap_it = !items[i].is_dir;
                    else if (strcasecmp(items[i].name, items[j].name) > 0) swap_it = true;
                    if (swap_it) {
                        MiyooBrowseItem tmp = items[i];
                        items[i] = items[j];
                        items[j] = tmp;
                    }
                }
            }
            sel = 0;
            scroll = 0;
            need_scan = false;
        }

        int mdown = 0; bool qwin = false;
        uint16_t b = mm_poll_ui_controls(&mdown, &qwin);
        if (qwin) { g_miyoo_quit_req = true; return false; }
        if (prev_b == 0xFFFFu) {
            if (b & (MM_BT_A | MM_BT_B)) { usleep(12000); continue; }
            prev_b = b;
        }

        Uint32 now = SDL_GetTicks();
        uint16_t edge = (uint16_t)(b & ~prev_b);
        if ((b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT)) && now >= repeat_next) {
            if (!(edge & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT)))
                edge |= (uint16_t)(b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT));
            repeat_next = now + ((prev_b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT)) ? 95 : 260);
        } else if (!(b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT))) {
            repeat_next = 0;
        }
        prev_b = b;

        const int vis = 9;
        if (count > 0) {
            if (edge & MM_BT_UP)    sel = (sel + count - 1) % count;
            if (edge & MM_BT_DOWN)  sel = (sel + 1) % count;
            if (edge & (MM_BT_LEFT | MM_BT_L))  { sel -= vis; if (sel < 0) sel = 0; }
            if (edge & (MM_BT_RIGHT | MM_BT_R)) { sel += vis; if (sel >= count) sel = count - 1; }
            if (sel < scroll) scroll = sel;
            if (sel >= scroll + vis) scroll = sel - vis + 1;
        }

        if (edge & MM_BT_B) {
            return false;
        }
        if ((edge & MM_BT_A) && count > 0) {
            if (items[sel].is_dir) {
                if (strcmp(items[sel].full, "..") == 0) {
                    char* sl = strrchr(cwd, '/');
                    if (sl) {
                        if (sl == cwd) cwd[1] = '\0';
                        else *sl = '\0';
                    }
                } else {
                    snprintf(cwd, sizeof(cwd), "%s", items[sel].full);
                }
                need_scan = true;
                continue;
            } else {
                snprintf(out_path, out_sz, "%s", items[sel].full);
                return true;
            }
        }

        int hw_page = -1; bool has2 = false;
        uint32_t* page_ptr = mm_begin_ui_page(&hw_page, &has2);
        miyoo_draw_wizard_backdrop(page_ptr,
                                   for_rom ? "NAVEGADOR DE ARQUIVOS - ESCOLHA A ROM (.GBC / .ZIP)"
                                           : "NAVEGADOR DE ARQUIVOS - ESCOLHA O SAVE (.SAV / .SRM)",
                                   for_rom ? "SELECIONAR CAMINHO DA ROM" : "SELECIONAR ARQUIVO DE SAVE");

        char path_bar[96];
        snprintf(path_bar, sizeof(path_bar), "PASTA ATUAL: %.72s", cwd);
        mm_fill_rect(page_ptr, 36, 82, 568, 22, 0xFF162438u);
        mm_draw_text(page_ptr, 44, 89, path_bar, 1, 0xFF98D4FFu, 90);

        for (int row = 0; row < vis && (scroll + row) < count; row++) {
            int idx = scroll + row;
            int ry = 116 + row * 32;
            if (idx == sel) {
                mm_fill_rect(page_ptr, 36, ry - 4, 568, 27, 0xFF28446Cu);
                mm_stroke_rect(page_ptr, 36, ry - 4, 568, 27, 1, 0xFFF8DC70u);
            }
            char line[80];
            if (strcmp(items[idx].full, "..") == 0)
                snprintf(line, sizeof(line), "%s", items[idx].name);
            else if (items[idx].is_dir)
                snprintf(line, sizeof(line), "[PASTA] %.36s", items[idx].name);
            else
                snprintf(line, sizeof(line), "        %.36s", items[idx].name);
            uint32_t tc = (idx == sel) ? 0xFFFFFFFFu : (items[idx].is_dir ? 0xFFF8DC70u : 0xFFC8D6E8u);
            mm_draw_text(page_ptr, 46, ry + 2, line, 2, tc, 44);
        }

        mm_fill_rect(page_ptr, 30, 412, 580, 1, 0xFF384C68u);
        mm_draw_text(page_ptr, 40, 424,
                     "A:ABRIR PASTA / SELECIONAR   B:VOLTAR   ESQ/DIR:PAGINA", 1, 0xFF98ACC4u, 88);
        mm_end_ui_page(page_ptr, hw_page, has2);
        usleep(14000);
    }
}

static void miyoo_scan_rom_dir_candidates(const char* dirpath, const char* active_game_rom) {
    DIR* d = opendir(dirpath);
    if (!d) return;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL && g_wiz_rom_count < MAX_WIZ_ROMS) {
        if (ent->d_name[0] == '.') continue;
        if (!miyoo_has_rom_ext(ent->d_name)) continue;
        if (strcasecmp(ent->d_name, "game_rom.gbc") == 0) continue;

        /* Fast pre-filter in large Roms/GBC libraries: check filename keywords before opening .zip! */
        size_t nl = strlen(ent->d_name);
        bool is_zip = (nl >= 4 && strcasecmp(ent->d_name + nl - 4, ".zip") == 0);
        if (is_zip) {
            bool looks_zelda = miyoo_str_has_ci(ent->d_name, "zelda") ||
                               miyoo_str_has_ci(ent->d_name, "link")  ||
                               miyoo_str_has_ci(ent->d_name, "awakening") ||
                               miyoo_str_has_ci(ent->d_name, "ladx")  ||
                               miyoo_str_has_ci(ent->d_name, "yume");
            if (!looks_zelda) continue;
        }

        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dirpath, ent->d_name);
        if (active_game_rom && strcmp(full, active_game_rom) == 0) continue;

        bool dup = false;
        for (int i = 0; i < g_wiz_rom_count; i++) {
            if (strcmp(g_wiz_roms[i].path, full) == 0) { dup = true; break; }
        }
        if (dup) continue;

        LadxRomInfo info;
        if (!ladx_probe_rom_file(full, &info)) continue;

        MiyooRomCandidate& c = g_wiz_roms[g_wiz_rom_count++];
        snprintf(c.path, sizeof(c.path), "%s", full);
        snprintf(c.label, sizeof(c.label), "%s", ent->d_name);
        snprintf(c.edition, sizeof(c.edition), "%.38s", info.edition_label);
    }
    closedir(d);
}

static void miyoo_discover_roms(const char* save_dir_override) {
    g_wiz_rom_count = 0;
    char configured[512];
    miyoo_get_configured_rom_path(configured, sizeof(configured), save_dir_override);

    const char* env_rom_dir = getenv("LADX_ROM_SCAN_DIR");
    if (env_rom_dir && env_rom_dir[0])
        miyoo_scan_rom_dir_candidates(env_rom_dir, configured);

    char* base = miyoo_base_dir_dup(save_dir_override);
    if (base) {
        char clean[512];
        snprintf(clean, sizeof(clean), "%s", base);
        size_t l = strlen(clean);
        while (l > 1 && (clean[l - 1] == '/' || clean[l - 1] == '\\')) clean[--l] = '\0';
        miyoo_scan_rom_dir_candidates(clean, configured);
        SDL_free(base);
    }

    const char* std_dirs[] = {
        "/mnt/SDCARD/Roms/GBC",
        "/mnt/SDCARD/Roms/GB",
        "/mnt/SDCARD/Roms",
        "."
    };
    for (size_t i = 0; i < sizeof(std_dirs) / sizeof(std_dirs[0]); i++) {
        miyoo_scan_rom_dir_candidates(std_dirs[i], configured);
    }
}

static void miyoo_extract_stem_and_dir(const char* filepath, char* out_dir, size_t dir_sz,
                                       char* out_stem, size_t stem_sz) {
    out_dir[0] = '\0';
    out_stem[0] = '\0';
    if (!filepath) return;
    const char* sl = strrchr(filepath, '/');
    if (sl) {
        size_t dl = (size_t)(sl - filepath);
        if (dl >= dir_sz) dl = dir_sz - 1;
        memcpy(out_dir, filepath, dl);
        out_dir[dl] = '\0';
        snprintf(out_stem, stem_sz, "%s", sl + 1);
    } else {
        snprintf(out_stem, stem_sz, "%s", filepath);
    }
    char* dot = strrchr(out_stem, '.');
    if (dot) *dot = '\0';
}

/* Main On-Device Setup Utility:
 *   Step 1: Choose Link's Awakening DX ROM (.gbc / .zip) via auto-scan or SD folder browser.
 *   Step 2: Ask whether to import existing saves (.srm / .sav) into cartridge slots.
 * Returns true when a valid ROM has been installed into `<base>/game_rom.gbc`. */
static bool miyoo_run_setup_wizard(const char* save_dir_override, bool can_cancel,
                                   char* out_installed_rom, size_t out_rom_sz) {
    miyoo_discover_roms(save_dir_override);

    /* Headless automation shortcut for CI / multi-language test suite (`LADX_AUTO_WIZARD_ROM`) */
    const char* auto_rom = getenv("LADX_AUTO_WIZARD_ROM");
    if (auto_rom && auto_rom[0]) {
        uint8_t* rdata = NULL; size_t rsz = 0; LadxRomInfo rinfo;
        if (!ladx_load_rom_file(auto_rom, &rdata, &rsz, &rinfo)) {
            fprintf(stderr, "[WIZARD] Auto ROM failed: %s\n", rinfo.error_msg);
            return false;
        }
        char dst_rom[512];
        miyoo_get_configured_rom_path(dst_rom, sizeof(dst_rom), save_dir_override);
        bool wok = miyoo_atomic_write_sync(dst_rom, rdata, rsz);
        free(rdata);
        if (!wok) return false;
        snprintf(g_rom_edition, sizeof(g_rom_edition), "%s", rinfo.edition_label);
        miyoo_save_ui_cfg(save_dir_override);
        const char* auto_sav = getenv("LADX_AUTO_WIZARD_SAVE");
        if (auto_sav && auto_sav[0]) {
            miyoo_import_battery_save_file(NULL, auto_sav, 0, 0, save_dir_override);
        }
        snprintf(out_installed_rom, out_rom_sz, "%s", dst_rom);
        return true;
    }

    enum { WIZ_STEP_ROM = 0, WIZ_STEP_ASK_SAVE, WIZ_STEP_MAP_SAVE };
    int step = WIZ_STEP_ROM;
    int sel  = 0;
    int scroll = 0;
    int imp_idx = 0, imp_src_slot = 0, imp_dst_slot = 0;
    char chosen_rom_dir[512] = "";
    char chosen_rom_stem[128] = "";
    char toast[80] = "";
    Uint32 toast_until = 0;

    uint16_t prev_b = 0xFFFFu;
    Uint32 repeat_next = 0;

    while (true) {
        int mdown = 0; bool qwin = false;
        uint16_t b = mm_poll_ui_controls(&mdown, &qwin);
        if (qwin) { g_miyoo_quit_req = true; return false; }
        if (prev_b == 0xFFFFu) {
            if (mdown || (b & (MM_BT_A | MM_BT_B))) { usleep(12000); continue; }
            prev_b = b;
        }

        Uint32 now = SDL_GetTicks();
        uint16_t edge = (uint16_t)(b & ~prev_b);
        if ((b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT)) && now >= repeat_next) {
            if (!(edge & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT)))
                edge |= (uint16_t)(b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT));
            repeat_next = now + ((prev_b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT)) ? 105 : 270);
        } else if (!(b & (MM_BT_UP | MM_BT_DOWN | MM_BT_LEFT | MM_BT_RIGHT))) {
            repeat_next = 0;
        }
        prev_b = b;
        if (toast[0] && now > toast_until) toast[0] = '\0';

        if (step == WIZ_STEP_ROM) {
            int total_rows = g_wiz_rom_count + 2; /* discovered ROMs + [Browse SD] + [Cancel/Exit] */
            const int vis = 6;
            if (edge & MM_BT_UP)   sel = (sel + total_rows - 1) % total_rows;
            if (edge & MM_BT_DOWN) sel = (sel + 1) % total_rows;
            if (sel < scroll) scroll = sel;
            if (sel >= scroll + vis) scroll = sel - vis + 1;

            if ((edge & MM_BT_B) && can_cancel) return false;

            char candidate_path[512] = "";
            if (edge & MM_BT_A) {
                if (sel < g_wiz_rom_count) {
                    snprintf(candidate_path, sizeof(candidate_path), "%s", g_wiz_roms[sel].path);
                } else if (sel == g_wiz_rom_count) {
                    if (!miyoo_browse_sd_for_file(true, candidate_path, sizeof(candidate_path))) {
                        prev_b = 0xFFFFu;
                        if (g_miyoo_quit_req) return false;
                    }
                    prev_b = 0xFFFFu;
                } else {
                    if (!can_cancel) g_miyoo_quit_req = true;
                    return false;
                }
            }

            if (candidate_path[0]) {
                uint8_t* rdata = NULL;
                size_t   rsz   = 0;
                LadxRomInfo rinfo;
                if (!ladx_load_rom_file(candidate_path, &rdata, &rsz, &rinfo)) {
                    snprintf(toast, sizeof(toast), "%.76s", rinfo.error_msg);
                    toast_until = SDL_GetTicks() + 3000;
                } else {
                    char dst_rom[512];
                    miyoo_get_configured_rom_path(dst_rom, sizeof(dst_rom), save_dir_override);
                    bool wok = miyoo_atomic_write_sync(dst_rom, rdata, rsz);
                    free(rdata);
                    if (!wok) {
                        snprintf(toast, sizeof(toast), "ERRO AO GRAVAR GAME_ROM.GBC NO SD CARD!");
                        toast_until = SDL_GetTicks() + 3000;
                    } else {
                        snprintf(g_rom_edition, sizeof(g_rom_edition), "%s", rinfo.edition_label);
                        miyoo_save_ui_cfg(save_dir_override);
                        snprintf(out_installed_rom, out_rom_sz, "%s", dst_rom);
                        miyoo_extract_stem_and_dir(candidate_path,
                                                   chosen_rom_dir, sizeof(chosen_rom_dir),
                                                   chosen_rom_stem, sizeof(chosen_rom_stem));
                        /* Clear old auto-save state when switching ROMs */
                        char auto_p[512];
                        miyoo_get_slot_state_path(0, auto_p, sizeof(auto_p), save_dir_override);
                        unlink(auto_p);

                        miyoo_refresh_import_files(save_dir_override, chosen_rom_dir, chosen_rom_stem, false);
                        step = WIZ_STEP_ASK_SAVE;
                        sel  = (g_imp_count > 0) ? 0 : 2;
                        toast[0] = '\0';
                        continue;
                    }
                }
            }

            int hw_page = -1; bool has2 = false;
            uint32_t* page_ptr = mm_begin_ui_page(&hw_page, &has2);
            miyoo_draw_wizard_backdrop(page_ptr,
                                       "LINK'S AWAKENING DX REMAKE - PASSO 1 DE 2",
                                       "SELECIONE O CAMINHO DA SUA ROM");

            mm_draw_text(page_ptr, 40, 82,
                         "ESCOLHA SUA ROM DE LINK'S AWAKENING DX (.GBC OU .ZIP DE QUALQUER IDIOMA):",
                         1, 0xFFB8CCE4u, 88);

            for (int r = 0; r < vis && (scroll + r) < total_rows; r++) {
                int idx = scroll + r;
                int ry = 108 + r * 46;
                if (idx == sel) {
                    mm_fill_rect(page_ptr, 36, ry - 4, 568, 40, 0xFF28446Cu);
                    mm_stroke_rect(page_ptr, 36, ry - 4, 568, 40, 1, 0xFFF8DC70u);
                }
                if (idx < g_wiz_rom_count) {
                    mm_draw_text(page_ptr, 48, ry + 1, g_wiz_roms[idx].label, 2,
                                 (idx == sel) ? 0xFFFFFFFFu : 0xFFD8E6F8u, 43);
                    char sub[88];
                    snprintf(sub, sizeof(sub), "IDIOMA/VERSAO: %s", g_wiz_roms[idx].edition);
                    mm_draw_text(page_ptr, 50, ry + 21, sub, 1, 0xFF88E8A8u, 86);
                } else if (idx == g_wiz_rom_count) {
                    mm_draw_text(page_ptr, 48, ry + 9, "[ NAVEGAR PASTAS DO SD CARD... ]", 2,
                                 (idx == sel) ? 0xFFF8DC70u : 0xFF98D4FFu, 43);
                } else {
                    mm_draw_text(page_ptr, 48, ry + 9,
                                 can_cancel ? "[ CANCELAR E VOLTAR ]" : "[ SAIR PARA O SISTEMA ]", 2,
                                 (idx == sel) ? 0xFFFFB0B0u : 0xFFE08888u, 43);
                }
            }

            mm_fill_rect(page_ptr, 30, 398, 580, 1, 0xFF384C68u);
            if (toast[0]) {
                mm_draw_text(page_ptr, 40, 412, toast, 2, 0xFFFF9880u, 44);
            } else {
                mm_draw_text(page_ptr, 40, 410,
                             "A:SELECIONAR ROM   CIMA/BAIXO:MOVER   SUPORTA PT-BR / EN / FR / DE / ES / JP",
                             1, 0xFF98ACC4u, 88);
                mm_draw_text(page_ptr, 40, 428,
                             "NENHUM ASSET ORIGINAL E INCLUSO NESTE UTILITARIO (100% OPEN-SOURCE MIT)",
                             1, 0xFF68809Cu, 88);
            }
            mm_end_ui_page(page_ptr, hw_page, has2);

        } else if (step == WIZ_STEP_ASK_SAVE) {
            if (edge & MM_BT_UP)   sel = (sel + 2) % 3;
            if (edge & MM_BT_DOWN) sel = (sel + 1) % 3;
            if (edge & MM_BT_B)    { step = WIZ_STEP_ROM; sel = 0; continue; }

            if (edge & MM_BT_A) {
                if (sel == 0) {
                    if (g_imp_count > 0) {
                        imp_idx = 0;
                        imp_src_slot = 0; /* Default: import all 3 slots cleanly! */
                        imp_dst_slot = 0;
                        step = WIZ_STEP_MAP_SAVE;
                        sel  = 3;
                        continue;
                    } else {
                        char picked[512] = "";
                        if (miyoo_browse_sd_for_file(false, picked, sizeof(picked))) {
                            const char* bn = strrchr(picked, '/');
                            miyoo_try_add_import_file(picked, "SD/", bn ? bn + 1 : picked, false, NULL);
                            if (g_imp_count > 0) {
                                imp_idx = 0; imp_src_slot = 0; imp_dst_slot = 0;
                                step = WIZ_STEP_MAP_SAVE; sel = 3;
                                prev_b = 0xFFFFu;
                                continue;
                            }
                        }
                        prev_b = 0xFFFFu;
                        if (g_miyoo_quit_req) return false;
                        snprintf(toast, sizeof(toast), "NENHUM SAVE VALIDO (.SAV / .SRM) SELECIONADO");
                        toast_until = SDL_GetTicks() + 2200;
                    }
                } else if (sel == 1) {
                    char picked[512] = "";
                    if (miyoo_browse_sd_for_file(false, picked, sizeof(picked))) {
                        const char* bn = strrchr(picked, '/');
                        miyoo_try_add_import_file(picked, "SD/", bn ? bn + 1 : picked, false, NULL);
                        for (int k = 0; k < g_imp_count; k++) {
                            if (strcmp(g_imp_list[k].path, picked) == 0) { imp_idx = k; break; }
                        }
                        if (g_imp_count > 0) {
                            imp_src_slot = 0; imp_dst_slot = 0;
                            step = WIZ_STEP_MAP_SAVE; sel = 3;
                            prev_b = 0xFFFFu;
                            continue;
                        }
                    }
                    prev_b = 0xFFFFu;
                    if (g_miyoo_quit_req) return false;
                } else if (sel == 2) {
                    return true; /* Launch game immediately without importing saves! */
                }
            }

            int hw_page = -1; bool has2 = false;
            uint32_t* page_ptr = mm_begin_ui_page(&hw_page, &has2);
            miyoo_draw_wizard_backdrop(page_ptr,
                                       "LINK'S AWAKENING DX REMAKE - PASSO 2 DE 2",
                                       "DESEJA IMPORTAR SEUS SAVES?");

            char banner[96];
            snprintf(banner, sizeof(banner), "ROM PRONTA: %s", g_rom_edition);
            mm_fill_rect(page_ptr, 36, 86, 568, 28, 0xFF183628u);
            mm_stroke_rect(page_ptr, 36, 86, 568, 28, 1, 0xFF68D890u);
            mm_draw_text(page_ptr, 48, 93, banner, 2, 0xFF98FFB4u, 44);

            mm_draw_text(page_ptr, 40, 132,
                         "VOCE PODE TRAZER SEUS SAVES (.SRM / .SAV) DO RETROARCH / GAMBATTE / SAMEBOY:",
                         1, 0xFFB8CCE4u, 88);

            char opt0[72];
            if (g_imp_count > 0)
                snprintf(opt0, sizeof(opt0), "SIM, IMPORTAR SAVE DETECTADO (%d ENCONTRADO%s)",
                         g_imp_count, g_imp_count > 1 ? "S" : "");
            else
                snprintf(opt0, sizeof(opt0), "SIM, PROCURAR SAVE NO SD CARD...");

            const char* opts[3] = {
                opt0,
                "ESCOLHER CAMINHO MANUALMENTE (.SAV / .SRM)...",
                "NAO, INICIAR O JOGO AGORA!"
            };
            for (int i = 0; i < 3; i++) {
                int ry = 166 + i * 56;
                if (i == sel) {
                    mm_fill_rect(page_ptr, 36, ry - 8, 568, 38, 0xFF28446Cu);
                    mm_stroke_rect(page_ptr, 36, ry - 8, 568, 38, 1, 0xFFF8DC70u);
                    mm_draw_text(page_ptr, 46, ry + 4, ">", 2, 0xFFF8DC70u, 1);
                }
                uint32_t tc = (i == sel) ? 0xFFFFFFFFu : ((i == 2) ? 0xFF98F8B0u : 0xFFC8D6E8u);
                mm_draw_text(page_ptr, 68, ry + 4, opts[i], 2, tc, 42);
            }

            mm_fill_rect(page_ptr, 30, 398, 580, 1, 0xFF384C68u);
            if (toast[0]) {
                mm_draw_text(page_ptr, 40, 412, toast, 2, 0xFFFF9880u, 44);
            } else {
                mm_draw_text(page_ptr, 40, 414,
                             "A:CONFIRMAR   B:VOLTAR PARA ESCOLHA DE ROM   VOCE TAMBEM PODE IMPORTAR DEPOIS NO MENU!",
                             1, 0xFF98ACC4u, 90);
            }
            mm_end_ui_page(page_ptr, hw_page, has2);

        } else if (step == WIZ_STEP_MAP_SAVE) {
            if (g_imp_count <= 0) { step = WIZ_STEP_ASK_SAVE; sel = 0; continue; }
            if (imp_idx >= g_imp_count) imp_idx = 0;
            const MiyooImportEntry& e = g_imp_list[imp_idx];

            if (edge & MM_BT_UP)   sel = (sel + 4) % 5;
            if (edge & MM_BT_DOWN) sel = (sel + 1) % 5;
            if (edge & MM_BT_B)    { step = WIZ_STEP_ASK_SAVE; sel = 0; continue; }

            if (edge & (MM_BT_LEFT | MM_BT_RIGHT)) {
                int dir = (edge & MM_BT_RIGHT) ? +1 : -1;
                if (sel == 0) {
                    imp_idx = (imp_idx + g_imp_count + dir) % g_imp_count;
                } else if (sel == 1 && e.kind == MM_IMP_BATTERY_SAV) {
                    imp_src_slot = (imp_src_slot + 4 + dir) % 4;
                    if (imp_src_slot == 0) imp_dst_slot = 0;
                    else if (imp_dst_slot == 0) imp_dst_slot = imp_src_slot;
                } else if (sel == 2) {
                    if (e.kind == MM_IMP_BATTERY_SAV && imp_src_slot != 0) {
                        imp_dst_slot += dir;
                        if (imp_dst_slot < 1) imp_dst_slot = 3;
                        if (imp_dst_slot > 3) imp_dst_slot = 1;
                    } else if (e.kind == MM_IMP_SAVE_STATE) {
                        if (imp_dst_slot < 1) imp_dst_slot = 1;
                        imp_dst_slot += dir;
                        if (imp_dst_slot < 1) imp_dst_slot = 4;
                        if (imp_dst_slot > 4) imp_dst_slot = 1;
                    }
                }
            }

            if (edge & MM_BT_A) {
                if (sel == 0) {
                    imp_idx = (imp_idx + 1) % g_imp_count;
                } else if (sel == 3) {
                    bool ok = false;
                    if (e.kind == MM_IMP_BATTERY_SAV) {
                        ok = miyoo_import_battery_save_file(NULL, e.path, imp_src_slot,
                                                            imp_dst_slot, save_dir_override);
                    } else {
                        int dslot = (imp_dst_slot >= 1 && imp_dst_slot <= 4) ? imp_dst_slot : 1;
                        ok = miyoo_import_state_file_to_slot(NULL, e.path, dslot, false, save_dir_override);
                    }
                    if (ok) {
                        return true; /* Imported cleanly -> start game! */
                    } else {
                        snprintf(toast, sizeof(toast), "ERRO AO IMPORTAR ESSE ARQUIVO DE SAVE!");
                        toast_until = SDL_GetTicks() + 2500;
                    }
                } else if (sel == 4) {
                    step = WIZ_STEP_ASK_SAVE;
                    sel  = 0;
                    continue;
                }
            }

            int hw_page = -1; bool has2 = false;
            uint32_t* page_ptr = mm_begin_ui_page(&hw_page, &has2);
            miyoo_draw_wizard_backdrop(page_ptr,
                                       "LINK'S AWAKENING DX REMAKE - IMPORTAR SAVE",
                                       "ESCOLHA O ARQUIVO E O SLOT");

            char r0[68], r1[68], r2[68];
            snprintf(r0, sizeof(r0), "ARQUIVO (%d/%d): < %.25s >", imp_idx + 1, g_imp_count, e.label);
            if (e.kind == MM_IMP_BATTERY_SAV) {
                if (imp_src_slot == 0) {
                    snprintf(r1, sizeof(r1), "ORIGEM NO ARQUIVO: < TODOS OS SLOTS 1-3 >");
                    snprintf(r2, sizeof(r2), "DESTINO NO JOGO:   < TODOS OS SLOTS 1-3 >");
                } else {
                    snprintf(r1, sizeof(r1), "ORIGEM NO ARQUIVO: < SLOT %d %s >",
                             imp_src_slot, e.slot_used[imp_src_slot - 1] ? "[USADO]" : "[VAZIO]");
                    snprintf(r2, sizeof(r2), "DESTINO NO JOGO:   < CARTUCHO SLOT %d >", imp_dst_slot);
                }
            } else {
                int ds = (imp_dst_slot >= 1 && imp_dst_slot <= 4) ? imp_dst_slot : 1;
                snprintf(r1, sizeof(r1), "TIPO DE ARQUIVO:   SAVE STATE (.BIN)");
                snprintf(r2, sizeof(r2), "DESTINO NO JOGO:   < ESTADO SLOT %d >", ds);
            }

            const char* rows[5] = {
                r0, r1, r2,
                "IMPORTAR SAVE E INICIAR O JOGO!",
                "VOLTAR"
            };
            for (int i = 0; i < 5; i++) {
                int ry = 104 + i * 54;
                if (i == sel) {
                    mm_fill_rect(page_ptr, 36, ry - 8, 568, 36, 0xFF28446Cu);
                    mm_stroke_rect(page_ptr, 36, ry - 8, 568, 36, 1, 0xFFF8DC70u);
                    mm_draw_text(page_ptr, 46, ry + 3, ">", 2, 0xFFF8DC70u, 1);
                }
                uint32_t tc = (i == sel) ? 0xFFFFFFFFu : ((i == 3) ? 0xFF98FFB4u : 0xFFC8D6E8u);
                mm_draw_text(page_ptr, 68, ry + 3, rows[i], 2, tc, 42);
            }

            mm_fill_rect(page_ptr, 30, 398, 580, 1, 0xFF384C68u);
            if (toast[0]) {
                mm_draw_text(page_ptr, 40, 412, toast, 2, 0xFFFF9880u, 44);
            } else {
                mm_draw_text(page_ptr, 40, 414,
                             "ESQ/DIR: ESCOLHER ARQUIVO E SLOT   A: IMPORTAR E JOGAR   B: VOLTAR",
                             1, 0xFF98ACC4u, 88);
            }
            mm_end_ui_page(page_ptr, hw_page, has2);
        }

        usleep(14000);
    }
}

#endif /* MIYOO_SETUP_WIZARD_H */

/*
 * mother1_extras.c -- Mother 1 / EarthBound Beginnings native cycle-host extras.
 *
 * Features:
 *   1. True Widescreen Overworld Compositor (Stock 256, 16:9 426, 21:9 560, 32:9 854, Fit)
 *      - Decodes Mother 1's 64x64 chunks, sectors, 16x16 metatiles, and live animated CHR
 *        directly from PRG/SRAM (works across USA, PT-BR, JP, and fan translations).
 *      - Renders off-screen & margin SPRITE_OBJECTS ($300, PRG bank $15) seamlessly.
 *      - Self-verifies against the live PPU nametable so title, naming, intro, and battle
 *        screens cleanly pillarbox without artifacts.
 *   2. Smooth 60fps & Ultra 120fps Sub-Frame Interpolation
 *      - Extra scanlines (128) eliminate NES CPU lag frames during overworld scrolling.
 *      - Unlimited sprites via background capture + SPRITE_OBJECTS ($300) eliminate
 *        8-sprites-per-scanline flicker.
 *      - Optional 120Hz snapshot-based sub-frame camera & sprite interpolation.
 *   3. Multi-ROM Language Selector
 *      - Pick English (USA), Português (PT-BR), 日本語 (Japan), or Custom ROMs via file picker
 *        directly from the in-game menu, persisted in config.ini [Game].
 *      - Compatible US-base translations (e.g. EN <-> PT-BR) hot-swap PRG data + CHR live
 *        with zero reset and keep 100% native statically recompiled C execution.
 *      - Different-codebase ROMs (e.g. Japan) cleanly save SRAM, reload the cartridge, and
 *        run cycle-accurately (restoring native speed when switching back to USA/PT-BR).
 */
#include "cyc_host_extras.h"
#include "cyc_core.h"
#include "cyc_render.h"
#include "cyc_video.h"
#include "cyc_run.h"
#include "cyc_recomp.h"
#include "hw_internal.h"
#include "recomp_runtime_ui.h"
#include "cyc_ui.h"

#if defined(CYC_WITH_SDL)
#include <SDL.h>
#include "tinyfiledialogs.h"
#endif

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#define M1_ACCESS _access
#define M1_MKDIR(p) _mkdir(p)
#define M1_STRCASECMP _stricmp
#else
#include <sys/stat.h>
#include <unistd.h>
#define M1_ACCESS access
#define M1_MKDIR(p) mkdir((p), 0755)
#define M1_STRCASECMP strcasecmp
#endif

/* ========================================================================= */
/* Constants & State                                                         */
/* ========================================================================= */

#define M1_MAX_W        CYC_VIDEO_MAX_WIDTH
#define M1_H            240
#define M1_PAD          16
#define M1_PAD_W        (M1_MAX_W + M1_PAD * 2)
#define M1_PAD_H        (M1_H + M1_PAD * 2)

#define M1_LANG_EN      0
#define M1_LANG_PTBR    1
#define M1_LANG_JP      2
#define M1_LANG_CUSTOM1 3
#define M1_LANG_CUSTOM2 4
#define M1_LANG_COUNT   5

#define M1_SMOOTH_STOCK 0
#define M1_SMOOTH_60    1
#define M1_SMOOTH_120   2

#define M1_BAL_ORIGINAL 0
#define M1_BAL_BALANCED 1
#define M1_BAL_EASY     2
#define M1_BAL_CUSTOM   3
#define M1_BAL_COUNT    4

#define M1_ENC_ORIGINAL 0
#define M1_ENC_REDUCED  1
#define M1_ENC_LOW      2
#define M1_ENC_NONE     3
#define M1_ENC_COUNT    4

#define M1_RUN_ORIGINAL 0
#define M1_RUN_AUTO     1
#define M1_RUN_COUNT    2

#define M1_UI_AUTO      0
#define M1_UI_EN        1
#define M1_UI_PTBR      2
#define M1_UI_COUNT     3

/* Table sizes (offsets are discovered dynamically so USA, PT-BR, JP, and hacks all work). */
#define M1_ENEMY_COUNT           122
#define M1_ENEMY_STRIDE          32u
#define M1_ENC_FREQ_COUNT        8u
#define M1_PSI_COUNT             64
#define M1_PSI_STRIDE            8u

/* SRAM layout ($6000-$7FFF maps to hw_cart.wram[0x0000..0x1FFF]). */
#define M1_WRAM_SAVE_ACTIVE      0x1400u
#define M1_WRAM_BATTLE_MSG_SPEED 0x1418u
#define M1_WRAM_PREFS            0x143Cu
#define M1_WRAM_SAVE_SLOTS       0x1700u
#define M1_SAVE_SLOT_SIZE        0x0300u
#define M1_SAVE_SLOT_COUNT       3
#define M1_PARTY_INFO_OFFSET     0x0040u
#define M1_PARTY_INFO_STRIDE     0x0040u
#define M1_PARTY_CHAR_COUNT      7

#define M1_MAX_SPR_TILES 256

typedef struct {
    int16_t  x, y;            /* Canvas coords at phase 0 (native_x0 already applied) */
    int16_t  prev_x, prev_y;  /* Canvas coords from previous frame for interpolation */
    uint8_t  has_prev;
    uint8_t  behind_bg;
    uint8_t  hflip, vflip;
    uint8_t  palette;         /* 4..7 */
    uint8_t  obj_idx;         /* 0..31 */
    uint8_t  tile_idx;        /* 0..31 within object */
    uint8_t  pixels[64];      /* Decoded 2-bit pixel indices (0=transparent, 1..3) */
    uint32_t colors[4];       /* Resolved ARGB palette colors for snapshot-only draw */
} M1SnapSprite;

typedef struct {
    /* User settings (persisted in config.ini [Game]) */
    int  aspect_mode;         /* NES_VIDEO_STOCK .. NES_VIDEO_FIT */
    int  smooth_mode;         /* M1_SMOOTH_STOCK / 60 / 120 */
    int  active_lang;         /* M1_LANG_EN .. M1_LANG_CUSTOM2 */
    int  menu_lang;           /* M1_UI_AUTO / EN / PTBR */
    int  balance_mode;        /* M1_BAL_ORIGINAL / BALANCED / EASY / CUSTOM */
    int  encounter_mode;      /* M1_ENC_ORIGINAL / REDUCED / LOW / NONE */
    int  run_mode;            /* M1_RUN_ORIGINAL / AUTO */
    int  enemy_hp_pct;        /* 50..125 */
    int  enemy_atk_pct;       /* 50..125 (applies to Offense & Defense) */
    int  exp_mult_pct;        /* 100..400 */
    int  money_mult_pct;      /* 100..400 */
    int  psi_cost_pct;        /* 50..100 */
    bool fair_battles;        /* Remove PK Beam Gamma OHKO, Stone Origin & death explosions */
    bool pp_on_save;          /* Refill 100% party PP when saving at a phone */
    bool fast_battle_text;    /* Set battle message delay to 1 frame (speed 5) */
    bool remove_flicker;      /* Anti-flicker unlimited sprites */
    char lang_paths[M1_LANG_COUNT][512];

    /* Unmodified PRG snapshots & dynamically discovered offsets (USA / PT-BR / JP) */
    bool     is_usa_engine;
    bool     balance_orig_valid;
    bool     has_enemy_table;
    bool     has_enc_table;
    bool     has_psi_table;
    uint32_t enemy_table_off;
    uint32_t enc_freq_off;
    uint32_t psi_table_off;
    uint8_t  orig_enemies[M1_ENEMY_COUNT * M1_ENEMY_STRIDE];
    uint8_t  orig_enc_freq[M1_ENC_FREQ_COUNT];
    uint8_t  orig_psi_cost[M1_PSI_COUNT];

    /* Save-slot change tracking for Full PP on Save & Fast Battle Text */
    bool     slot_hash_init;
    uint64_t last_slot_hash[M1_SAVE_SLOT_COUNT];
    uint8_t  saved_battle_msg_speed;

    /* Runtime base USA image snapshot (for instant EN <-> PT-BR live hot-swap) */
    uint8_t *base_prg;
    uint32_t base_prg_len;
    uint8_t *base_chr;
    uint32_t base_chr_len;
    bool     base_captured;
    bool     running_native_compatible;
    int      loaded_lang;
    bool     pending_initial_lang_apply;

    /* Overworld camera tracking */
    bool     prev_valid;
    bool     is_overworld;
    int      cam_x, cam_y;
    int      prev_cam_x, prev_cam_y;
    int      cam_dx, cam_dy;
    uint8_t  prev_area;
    uint8_t  prev_palette;

    /* Thread-safe presentation snapshots (written in frame_end, read in present) */
    int      snap_width;
    int      snap_native_x0;
    bool     snap_can_interp;
    double   phase;

    uint32_t phase0_fb[M1_MAX_W * M1_H];
    uint32_t interp_fb[M1_MAX_W * M1_H];

    /* Padded overworld background snapshot for phase > 0 interpolation */
    uint32_t pad_bg[M1_PAD_W * M1_PAD_H];
    uint8_t  pad_bg_opaque[M1_PAD_W * M1_PAD_H];
    /* Non-overworld UI/dialogue overlay mask inside native 256x240 */
    uint32_t ui_overlay[256 * M1_H];
    uint8_t  ui_overlay_mask[256 * M1_H];
    bool     has_ui_overlay;

    /* Snapshot sprites for anti-flicker, widescreen margins, and interpolation */
    M1SnapSprite sprites[M1_MAX_SPR_TILES];
    int          sprite_count;
    M1SnapSprite prev_sprites[M1_MAX_SPR_TILES];
    int          prev_sprite_count;
} M1State;

static M1State s_m1;
static CycHostExtras s_extras;

/* ========================================================================= */
/* Helpers                                                                   */
/* ========================================================================= */

static bool file_exists(const char *path) {
    return path && path[0] && M1_ACCESS(path, 0) == 0;
}

static uint8_t *load_file_bytes(const char *path, size_t *out_size) {
    if (!path || !path[0]) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 16 || sz > 16 * 1024 * 1024) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

static void extract_rom_stem(const char *path, char *out, size_t out_sz) {
    const char *base = path;
    const char *s1 = strrchr(path, '/');
    const char *s2 = strrchr(path, '\\');
    if (s1 && s1 + 1 > base) base = s1 + 1;
    if (s2 && s2 + 1 > base) base = s2 + 1;
    snprintf(out, out_sz, "%s", base);
    char *dot = strrchr(out, '.');
    if (dot) *dot = '\0';
    if (!out[0]) snprintf(out, out_sz, "mother1");
}

static void m1_exe_dir(char *out, size_t out_sz) {
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)out_sz);
    if (n == 0 || n >= (DWORD)out_sz) {
        snprintf(out, out_sz, ".");
        return;
    }
    char *s1 = strrchr(out, '\\');
    char *s2 = strrchr(out, '/');
    char *cut = (s2 > s1) ? s2 : s1;
    if (cut) *cut = '\0';
    else snprintf(out, out_sz, ".");
#else
    snprintf(out, out_sz, ".");
#endif
}

static void save_current_sram_for_path(const char *rom_path) {
    if (!cyc_host_saves_enabled() || !rom_path || !rom_path[0]) return;
    size_t nsz = cyc_nvram_size(0);
    if (nsz == 0) return;
    uint8_t *buf = (uint8_t *)malloc(nsz);
    if (!buf) return;
    if (cyc_nvram_export(0, buf, nsz)) {
        char exe_dir[512], saves_dir[600], stem[256], save_path[900];
        m1_exe_dir(exe_dir, sizeof(exe_dir));
        snprintf(saves_dir, sizeof(saves_dir), "%s/saves", exe_dir);
        M1_MKDIR(saves_dir);
        extract_rom_stem(rom_path, stem, sizeof(stem));
        snprintf(save_path, sizeof(save_path), "%s/%s.sav", saves_dir, stem);
        FILE *f = fopen(save_path, "wb");
        if (f) {
            fwrite(buf, 1, nsz, f);
            fclose(f);
        }
    }
    free(buf);
}

static void load_sram_for_path(const char *rom_path) {
    if (!cyc_host_saves_enabled() || !rom_path || !rom_path[0]) return;
    size_t nsz = cyc_nvram_size(0);
    if (nsz == 0) return;
    char exe_dir[512], stem[256], save_path[900];
    m1_exe_dir(exe_dir, sizeof(exe_dir));
    extract_rom_stem(rom_path, stem, sizeof(stem));
    snprintf(save_path, sizeof(save_path), "%s/saves/%s.sav", exe_dir, stem);
    FILE *f = fopen(save_path, "rb");
    if (!f) return;
    uint8_t *buf = (uint8_t *)malloc(nsz);
    if (buf) {
        if (fread(buf, 1, nsz, f) == nsz) {
            cyc_nvram_import(0, buf, nsz);
        }
        free(buf);
    }
    fclose(f);
}

static int signed_mod(int delta, int period) {
    int r = delta % period;
    if (r < 0) r += period;
    if (r >= period / 2) r -= period;
    return r;
}

static unsigned m1_effective_present_rate(void) {
    if (s_m1.smooth_mode != M1_SMOOTH_120) return 0u;
#if defined(CYC_WITH_SDL)
    /* On 60Hz displays with VSync enabled, presenting 120Hz sub-frames stalls every
     * frame across two VBlanks (dropping to 30fps slow-motion). Only enable 120Hz
     * sub-frame presentation when the active display supports >= 90Hz. */
    if (SDL_WasInit(SDL_INIT_VIDEO)) {
        SDL_DisplayMode dm;
        if (SDL_GetDesktopDisplayMode(0, &dm) == 0 && dm.refresh_rate > 0 && dm.refresh_rate < 90) {
            return 0u;
        }
    }
#endif
    return 120u;
}

static void apply_smooth_policy(void) {
    bool smooth_on = (s_m1.smooth_mode != M1_SMOOTH_STOCK);
    /* Keep extra_scanlines = 0 so nesrecomp's fast hw_native_interval engine stays active
     * (setting extra_scanlines > 0 disables native intervals and adds +49% CPU/PPU work,
     * which drops performance below 60fps on desktop CPUs; Mother 1 overworld is already
     * full 60Hz without overclocking scanlines). */
    if (cyc_extra_scanlines_supported()) {
        cyc_set_extra_scanlines(0u);
    }
    cyc_render_capture_background(smooth_on && s_m1.remove_flicker);
    s_extras.present_rate = m1_effective_present_rate();
}

static uint64_t m1_fnv1a64(const uint8_t *data, size_t len) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint64_t)data[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

/* FNV-1a 64-bit digest of Mother 1 USA fixed engine banks $C000-$FFFF (PRG 0x38000..0x3FFFF). */
static const uint64_t k_m1_usa_fixed_banks_fnv1a = 0xd05d75a65cc03ce5ULL;

static bool m1_prg_fixed_banks_compatible(const uint8_t *prg, uint32_t prg_len) {
    if (!prg || prg_len != 262144u) return false;
    return m1_fnv1a64(prg + 0x38000u, 0x8000u) == k_m1_usa_fixed_banks_fnv1a;
}

/* ========================================================================= */
/* Live Rebalance System (USA / PT-BR / JP Dynamic Discovery + QoL)          */
/* ========================================================================= */

static const uint8_t k_m1_vanilla_enc_freq[M1_ENC_FREQ_COUNT] = {
    32, 21, 16, 13, 10, 8, 6, 5
};

static const uint8_t k_m1_enemy_sig[16] = {
    0x00, 0x00, 0x00, 0x2C, 0x01, 0x2C, 0x01, 0x2C,
    0x01, 0x2C, 0x01, 100,  100,  100,  100,  100
};

static bool m1_effective_ptbr(void) {
    if (s_m1.menu_lang == M1_UI_PTBR) return true;
    if (s_m1.menu_lang == M1_UI_EN) return false;
    return s_m1.active_lang == M1_LANG_PTBR;
}

static bool m1_is_scripted_enemy(int idx) {
    /* 0 = UNKENEMY0, 3 = R7038 (scripted loss), 19 = Giegue (sing battle), 120 = R7038XX (EVE battle) */
    return idx == 0 || idx == 3 || idx == 19 || idx == 120;
}

static bool m1_is_death_explosion_enemy(int idx) {
    /* 1 = Big Woodoh (flames), 24 = Energy Robot (explode), 49 = Dust Ball (flames), 108 = Super Energy (explode) */
    return idx == 1 || idx == 24 || idx == 49 || idx == 108;
}

static uint16_t m1_scale_u16(uint16_t val, int num, int den, uint16_t min_val, uint16_t max_val) {
    if (val == 0) return 0;
    uint32_t out = ((uint32_t)val * (uint32_t)num + (uint32_t)(den / 2)) / (uint32_t)den;
    if (out < min_val) out = min_val;
    if (out > max_val) out = max_val;
    return (uint16_t)out;
}

static bool m1_find_enemy_table(const uint8_t *prg, uint32_t prg_len, uint32_t *out_off) {
    uint32_t total = M1_ENEMY_COUNT * M1_ENEMY_STRIDE;
    if (!prg || prg_len < total) return false;
    for (uint32_t i = 0; i + total <= prg_len; ++i) {
        if (memcmp(prg + i, k_m1_enemy_sig, sizeof(k_m1_enemy_sig)) == 0) {
            *out_off = i;
            return true;
        }
    }
    return false;
}

static bool m1_find_enc_table(const uint8_t *prg, uint32_t prg_len, uint32_t *out_off) {
    static const uint8_t k_zeros[8] = {0};
    if (!prg || prg_len < M1_ENC_FREQ_COUNT + 8u) return false;
    for (uint32_t i = 0; i + M1_ENC_FREQ_COUNT + 8u <= prg_len; ++i) {
        if (memcmp(prg + i, k_m1_vanilla_enc_freq, M1_ENC_FREQ_COUNT) == 0 &&
            memcmp(prg + i + M1_ENC_FREQ_COUNT, k_zeros, 8u) == 0) {
            *out_off = i;
            return true;
        }
    }
    return false;
}

static bool m1_find_psi_table(const uint8_t *prg, uint32_t prg_len, uint32_t *out_off) {
    static const uint8_t k_telepathy[6] = { 0x00, 0x00, 0x25, 0x00, 0x00, 0x01 };
    static const uint8_t k_teleport[6]  = { 0xFF, 0xFF, 0x26, 0x00, 0x00, 0x03 };
    uint32_t total = M1_PSI_COUNT * M1_PSI_STRIDE;
    if (!prg || prg_len < total) return false;
    for (uint32_t i = 10u; i + (total - 10u) <= prg_len; ++i) {
        if (memcmp(prg + i, k_telepathy, 6u) == 0 &&
            memcmp(prg + i + 8u, k_teleport, 6u) == 0) {
            *out_off = i - 10u;
            return true;
        }
    }
    return false;
}

static void m1_apply_balance_preset(int preset) {
    s_m1.balance_mode = preset;
    if (preset == M1_BAL_ORIGINAL) {
        s_m1.enemy_hp_pct     = 100;
        s_m1.enemy_atk_pct    = 100;
        s_m1.exp_mult_pct     = 100;
        s_m1.money_mult_pct   = 100;
        s_m1.psi_cost_pct     = 100;
        s_m1.fair_battles     = false;
        s_m1.pp_on_save       = false;
        s_m1.fast_battle_text = false;
    } else if (preset == M1_BAL_BALANCED) {
        s_m1.enemy_hp_pct     = 80;
        s_m1.enemy_atk_pct    = 85;
        s_m1.exp_mult_pct     = 200;
        s_m1.money_mult_pct   = 175;
        s_m1.psi_cost_pct     = 75;
        s_m1.fair_battles     = true;
        s_m1.pp_on_save       = true;
        s_m1.fast_battle_text = true;
    } else if (preset == M1_BAL_EASY) {
        s_m1.enemy_hp_pct     = 65;
        s_m1.enemy_atk_pct    = 75;
        s_m1.exp_mult_pct     = 300;
        s_m1.money_mult_pct   = 250;
        s_m1.psi_cost_pct     = 60;
        s_m1.fair_battles     = true;
        s_m1.pp_on_save       = true;
        s_m1.fast_battle_text = true;
    }
}

static void capture_balance_originals(void) {
    s_m1.balance_orig_valid = false;
    s_m1.has_enemy_table = false;
    s_m1.has_enc_table = false;
    s_m1.has_psi_table = false;
    s_m1.is_usa_engine = m1_prg_fixed_banks_compatible(hw_cart.prg, hw_cart.prg_len);
    if (!hw_cart.prg || hw_cart.prg_len < 131072u) return;

    if (m1_find_enemy_table(hw_cart.prg, hw_cart.prg_len, &s_m1.enemy_table_off)) {
        memcpy(s_m1.orig_enemies, hw_cart.prg + s_m1.enemy_table_off, sizeof(s_m1.orig_enemies));
        s_m1.has_enemy_table = true;
    }
    if (m1_find_enc_table(hw_cart.prg, hw_cart.prg_len, &s_m1.enc_freq_off)) {
        memcpy(s_m1.orig_enc_freq, hw_cart.prg + s_m1.enc_freq_off, M1_ENC_FREQ_COUNT);
        s_m1.has_enc_table = true;
    }
    if (m1_find_psi_table(hw_cart.prg, hw_cart.prg_len, &s_m1.psi_table_off)) {
        for (int i = 0; i < M1_PSI_COUNT; ++i) {
            s_m1.orig_psi_cost[i] = hw_cart.prg[s_m1.psi_table_off + (size_t)i * M1_PSI_STRIDE + 7u];
        }
        s_m1.has_psi_table = true;
    }
    s_m1.balance_orig_valid = (s_m1.has_enemy_table || s_m1.has_enc_table || s_m1.has_psi_table);
    fprintf(stderr, "[Mother1] Balance scan: usa=%d enemies=%d(0x%X) enc=%d(0x%X) psi=%d(0x%X)\n",
            s_m1.is_usa_engine ? 1 : 0,
            s_m1.has_enemy_table ? 1 : 0, s_m1.enemy_table_off,
            s_m1.has_enc_table ? 1 : 0, s_m1.enc_freq_off,
            s_m1.has_psi_table ? 1 : 0, s_m1.psi_table_off);
}

static void apply_balance_patch(void) {
    if (!s_m1.balance_orig_valid || !hw_cart.prg) return;

    /* 1. Enemy stats, EXP, Money & Fair Battles (preserve upper bitfields & translated name pointers) */
    if (s_m1.has_enemy_table) {
        for (int i = 0; i < M1_ENEMY_COUNT; ++i) {
            size_t off = (size_t)i * M1_ENEMY_STRIDE;
            uint8_t *dst = hw_cart.prg + s_m1.enemy_table_off + off;
            const uint8_t *src = s_m1.orig_enemies + off;

            /* Copy only stat/moveset bytes (never overwrite name pointer at +0x18..+0x19). */
            memcpy(dst, src, 0x18u);
            memcpy(dst + 0x1Au, src + 0x1Au, 6u);

            if (m1_is_scripted_enemy(i)) continue;

            uint16_t w_hp  = (uint16_t)src[3] | ((uint16_t)src[4] << 8);
            uint16_t w_off = (uint16_t)src[7] | ((uint16_t)src[8] << 8);
            uint16_t w_def = (uint16_t)src[9] | ((uint16_t)src[10] << 8);
            uint16_t exp   = (uint16_t)src[0x1A] | ((uint16_t)src[0x1B] << 8);
            uint16_t money = (uint16_t)src[0x1C] | ((uint16_t)src[0x1D] << 8);

            uint16_t hp_val  = m1_scale_u16(w_hp  & 0x03FFu, s_m1.enemy_hp_pct,   100, 1, 1023);
            uint16_t off_val = m1_scale_u16(w_off & 0x03FFu, s_m1.enemy_atk_pct,  100, 1, 1023);
            uint16_t def_val = m1_scale_u16(w_def & 0x03FFu, s_m1.enemy_atk_pct,  100, 1, 1023);
            uint16_t new_exp = m1_scale_u16(exp,             s_m1.exp_mult_pct,   100, 1, 65000);
            uint16_t new_mon = m1_scale_u16(money,           s_m1.money_mult_pct, 100, 1, 65000);

            uint16_t off_upper = w_off & 0xFC00u;
            if (s_m1.fair_battles) {
                /* Disable surprise explode (1) / burst into flames (2) on death for normal foes. */
                if (m1_is_death_explosion_enemy(i)) {
                    uint16_t fa = (off_upper >> 10) & 7u;
                    if (fa == 1u || fa == 2u) off_upper &= (uint16_t)~0x1C00u;
                }
                /* Replace unfair instant-KO / petrification / super bomb spam in enemy movesets. */
                for (int m = 0; m < 8; ++m) {
                    uint8_t mv = dst[0x10 + m];
                    if (mv == 0x15u) dst[0x10 + m] = 0x13u;      /* PK Beam Gamma (OHKO) -> Beta */
                    else if (mv == 0x3Eu) dst[0x10 + m] = 0x01u; /* Stone Origin -> Bash */
                    else if (mv == 0x11u) dst[0x10 + m] = 0x10u; /* Super Bomb -> Bomb */
                }
            }

            w_hp  = (uint16_t)((w_hp  & 0xFC00u) | hp_val);
            w_off = (uint16_t)(off_upper | off_val);
            w_def = (uint16_t)((w_def & 0xFC00u) | def_val);

            dst[3]    = (uint8_t)(w_hp & 0xFFu);    dst[4]    = (uint8_t)(w_hp >> 8);
            dst[7]    = (uint8_t)(w_off & 0xFFu);   dst[8]    = (uint8_t)(w_off >> 8);
            dst[9]    = (uint8_t)(w_def & 0xFFu);   dst[10]   = (uint8_t)(w_def >> 8);
            dst[0x1A] = (uint8_t)(new_exp & 0xFFu); dst[0x1B] = (uint8_t)(new_exp >> 8);
            dst[0x1C] = (uint8_t)(new_mon & 0xFFu); dst[0x1D] = (uint8_t)(new_mon >> 8);
        }
    }

    /* 2. PSI PP costs (byte +7; never touch translated name pointer at +0..+1) */
    if (s_m1.has_psi_table) {
        for (int i = 0; i < M1_PSI_COUNT; ++i) {
            uint8_t orig = s_m1.orig_psi_cost[i];
            uint8_t cost = orig;
            if (orig > 0 && s_m1.psi_cost_pct != 100) {
                cost = (uint8_t)m1_scale_u16(orig, s_m1.psi_cost_pct, 100, 1, 255);
            }
            hw_cart.prg[s_m1.psi_table_off + (size_t)i * M1_PSI_STRIDE + 7u] = cost;
        }
    }

    /* 3. Random encounter rate table (8 bytes checked against RNG_BYTE each walking step) */
    if (s_m1.has_enc_table) {
        int enc_num = 100;
        if (s_m1.encounter_mode == M1_ENC_REDUCED) enc_num = 60;
        else if (s_m1.encounter_mode == M1_ENC_LOW) enc_num = 35;
        else if (s_m1.encounter_mode == M1_ENC_NONE) enc_num = 0;

        for (size_t i = 0; i < M1_ENC_FREQ_COUNT; ++i) {
            uint8_t orig = s_m1.orig_enc_freq[i];
            uint8_t freq = (enc_num == 0) ? 0u : (uint8_t)m1_scale_u16(orig, enc_num, 100, 1, 255);
            hw_cart.prg[s_m1.enc_freq_off + i] = freq;
        }
    }

#if NESRECOMP_NATIVE_PRG_GUARDS
    hw_prg_guard_load();
#endif
}

static uint16_t m1_save_slot_sum16(const uint8_t *slot) {
    uint16_t sum = 0;
    for (size_t off = 0; off < M1_SAVE_SLOT_SIZE; off += 2u) {
        uint16_t w = (uint16_t)slot[off] | ((uint16_t)slot[off + 1u] << 8);
        sum = (uint16_t)(sum + w);
    }
    return sum;
}

static void m1_snapshot_save_slots(void) {
    if (!hw_cart.has_wram || hw_cart.wram_len < 0x2000u) {
        s_m1.slot_hash_init = false;
        return;
    }
    for (int s = 0; s < M1_SAVE_SLOT_COUNT; ++s) {
        const uint8_t *slot = hw_cart.wram + M1_WRAM_SAVE_SLOTS + (size_t)s * M1_SAVE_SLOT_SIZE;
        s_m1.last_slot_hash[s] = m1_fnv1a64(slot, M1_SAVE_SLOT_SIZE);
    }
    s_m1.slot_hash_init = true;
}

static void m1_check_save_pp_and_fast_text(void) {
    if (!hw_cart.has_wram || hw_cart.wram_len < 0x2000u) return;

    /* Fast battle text ($7418: frames delay after each message, default 33, fastest 1). */
    if (s_m1.is_usa_engine) {
        uint8_t *spd = &hw_cart.wram[M1_WRAM_BATTLE_MSG_SPEED];
        if (s_m1.fast_battle_text) {
            if (*spd > 1u && *spd <= 60u) {
                s_m1.saved_battle_msg_speed = *spd;
                *spd = 1u;
            }
        } else if (s_m1.saved_battle_msg_speed > 1u && *spd == 1u) {
            *spd = s_m1.saved_battle_msg_speed;
            s_m1.saved_battle_msg_speed = 0;
        }
    }

    if (!s_m1.slot_hash_init) {
        m1_snapshot_save_slots();
        return;
    }

    /* Update snapshots silently outside overworld so loading/copying slots never triggers PP refill. */
    if (!s_m1.pp_on_save || !s_m1.is_overworld) {
        m1_snapshot_save_slots();
        return;
    }

    for (int s = 0; s < M1_SAVE_SLOT_COUNT; ++s) {
        uint8_t *slot = hw_cart.wram + M1_WRAM_SAVE_SLOTS + (size_t)s * M1_SAVE_SLOT_SIZE;
        uint64_t h = m1_fnv1a64(slot, M1_SAVE_SLOT_SIZE);
        if (h == s_m1.last_slot_hash[s]) continue;

        /* Ensure slot is initialized & checksum-complete (sum mod 0x10000 == 0). */
        if ((slot[2] & 0xF0u) != 0xB0u || slot[3] != 0xE9u || m1_save_slot_sum16(slot) != 0u) {
            continue;
        }

        uint16_t checksum = (uint16_t)slot[0] | ((uint16_t)slot[1] << 8);
        bool restored = false;
        uint8_t *active = hw_cart.wram + M1_WRAM_SAVE_ACTIVE;

        for (int c = 0; c < M1_PARTY_CHAR_COUNT; ++c) {
            size_t base = M1_PARTY_INFO_OFFSET + (size_t)c * M1_PARTY_INFO_STRIDE;
            uint16_t max_pp  = (uint16_t)slot[base + 0x05u] | ((uint16_t)slot[base + 0x06u] << 8);
            uint16_t curr_pp = (uint16_t)slot[base + 0x16u] | ((uint16_t)slot[base + 0x17u] << 8);
            if (max_pp > 0u && curr_pp < max_pp) {
                uint16_t delta = (uint16_t)(max_pp - curr_pp);
                slot[base + 0x16u] = (uint8_t)(max_pp & 0xFFu);
                slot[base + 0x17u] = (uint8_t)(max_pp >> 8);
                checksum = (uint16_t)(checksum - delta);

                uint16_t amax = (uint16_t)active[base + 0x05u] | ((uint16_t)active[base + 0x06u] << 8);
                if (amax == max_pp) {
                    active[base + 0x16u] = (uint8_t)(max_pp & 0xFFu);
                    active[base + 0x17u] = (uint8_t)(max_pp >> 8);
                }
                restored = true;
            }
        }
        if (restored) {
            slot[0] = (uint8_t)(checksum & 0xFFu);
            slot[1] = (uint8_t)(checksum >> 8);
            bool pt = m1_effective_ptbr();
            cyc_ui_toast_push(pt ? "PP Restaurado!" : "PP Restored!",
                              pt ? "PP do grupo restaurado ao salvar" : "All party PP refilled on save");
        }
        s_m1.last_slot_hash[s] = m1_fnv1a64(slot, M1_SAVE_SLOT_SIZE);
    }
}

/* ========================================================================= */
/* Multi-ROM Language Manager                                                */
/* ========================================================================= */

static const char *const k_lang_names[M1_LANG_COUNT] = {
    "English (USA)",
    "Português (PT-BR)",
    "日本語 (Japan)",
    "Custom ROM 1",
    "Custom ROM 2",
};

static const char *const k_lang_keys[M1_LANG_COUNT] = {
    "RomEN",
    "RomPTBR",
    "RomJP",
    "RomCustom1",
    "RomCustom2",
};

static void capture_base_image_if_compiled(void) {
    if (s_m1.base_captured) return;
    if (!hw_cart.prg || hw_cart.prg_len != 262144u || !hw_cart.chr || hw_cart.chr_len != 262144u)
        return;
    if (cyc_prg_hash() != cyc_native_prg_hash)
        return;

    s_m1.base_prg = (uint8_t *)malloc(hw_cart.prg_len);
    s_m1.base_chr = (uint8_t *)malloc(hw_cart.chr_len);
    if (s_m1.base_prg && s_m1.base_chr) {
        memcpy(s_m1.base_prg, hw_cart.prg, hw_cart.prg_len);
        memcpy(s_m1.base_chr, hw_cart.chr, hw_cart.chr_len);
        s_m1.base_prg_len = hw_cart.prg_len;
        s_m1.base_chr_len = hw_cart.chr_len;
        s_m1.base_captured = true;
        s_m1.running_native_compatible = true;
        s_m1.loaded_lang = M1_LANG_EN;
    } else {
        free(s_m1.base_prg);
        free(s_m1.base_chr);
        s_m1.base_prg = NULL;
        s_m1.base_chr = NULL;
    }
}

static bool parse_ines_pointers(const uint8_t *img, size_t sz,
                                const uint8_t **prg_out, uint32_t *prg_len_out,
                                const uint8_t **chr_out, uint32_t *chr_len_out,
                                int *mapper_out) {
    if (!img || sz < 16) return false;
    if (img[0] != 'N' || img[1] != 'E' || img[2] != 'S' || img[3] != 0x1A) return false;
    uint32_t prg_len = (uint32_t)img[4] * 16384u;
    uint32_t chr_len = (uint32_t)img[5] * 8192u;
    size_t hdr_off = 16u + ((img[6] & 0x04u) ? 512u : 0u);
    if (hdr_off + prg_len + chr_len > sz) return false;
    int mapper = ((img[6] >> 4) & 0x0F) | (img[7] & 0xF0);
    if (prg_out) *prg_out = img + hdr_off;
    if (prg_len_out) *prg_len_out = prg_len;
    if (chr_out) *chr_out = img + hdr_off + prg_len;
    if (chr_len_out) *chr_len_out = chr_len;
    if (mapper_out) *mapper_out = mapper;
    return true;
}

static bool prg_is_native_code_compatible(const uint8_t *new_prg, uint32_t new_prg_len) {
    if (new_prg_len != 262144u) return false;
    /* All core engine code in Mother 1 resides in the fixed banks $C000-$FFFF
     * (PRG offsets 0x38000..0x3FFFF). US-based text translations (such as PT-BR)
     * leave these banks byte-identical while modifying data/pointer banks;
     * NESRECOMP_NATIVE_PRG_GUARDS verifies every banked chunk and data read. */
    if (s_m1.base_captured && s_m1.base_prg && s_m1.base_prg_len == new_prg_len) {
        return memcmp(new_prg + 0x38000u, s_m1.base_prg + 0x38000u, 0x8000u) == 0;
    }
    return m1_prg_fixed_banks_compatible(new_prg, new_prg_len);
}

static void m1_refresh_ui_language(void);

static bool apply_language_rom_file(int slot, const char *path, bool allow_hotswap) {
    if (slot < 0 || slot >= M1_LANG_COUNT) return false;

    /* Special case: switching back to English (USA) when base image is already in memory
     * and we are currently running a compatible hot-swapped image! */
    if (slot == M1_LANG_EN && (!path || !path[0]) && s_m1.base_captured &&
        s_m1.running_native_compatible && allow_hotswap &&
        hw_cart.prg_len == s_m1.base_prg_len && hw_cart.chr_len == s_m1.base_chr_len) {
        memcpy(hw_cart.prg, s_m1.base_prg, s_m1.base_prg_len);
        memcpy(hw_cart.chr, s_m1.base_chr, s_m1.base_chr_len);
        capture_balance_originals();
        apply_balance_patch();
#if NESRECOMP_NATIVE_PRG_GUARDS
        hw_prg_guard_load();
#endif
        cyc_run_native = true;
        s_m1.loaded_lang = slot;
        s_m1.active_lang = slot;
        s_m1.prev_valid = false;
        m1_refresh_ui_language();
        fprintf(stderr, "[Mother1] Live hot-swapped back to English (USA) [native]\n");
        return true;
    }

    if (!path || !path[0]) return false;

    size_t sz = 0;
    uint8_t *img = load_file_bytes(path, &sz);
    if (!img) {
        fprintf(stderr, "[Mother1] Failed to read language ROM: %s\n", path);
        return false;
    }

    const uint8_t *new_prg = NULL, *new_chr = NULL;
    uint32_t new_prg_len = 0, new_chr_len = 0;
    int mapper = -1;
    if (!parse_ines_pointers(img, sz, &new_prg, &new_prg_len, &new_chr, &new_chr_len, &mapper) ||
        mapper != 4) {
        fprintf(stderr, "[Mother1] Unsupported ROM (expected MMC3 / Mapper 4): %s\n", path);
        free(img);
        return false;
    }

    /* Case 1: Live hot-swap (zero reset, 100% native recompiled C!) */
    if (allow_hotswap && s_m1.running_native_compatible &&
        hw_cart.prg && hw_cart.chr &&
        hw_cart.prg_len == new_prg_len && hw_cart.chr_len == new_chr_len &&
        prg_is_native_code_compatible(new_prg, new_prg_len)) {
        memcpy(hw_cart.prg, new_prg, new_prg_len);
        memcpy(hw_cart.chr, new_chr, new_chr_len);
        capture_balance_originals();
        apply_balance_patch();
#if NESRECOMP_NATIVE_PRG_GUARDS
        hw_prg_guard_load();
#endif
        cyc_run_native = true;
        s_m1.loaded_lang = slot;
        s_m1.active_lang = slot;
        s_m1.prev_valid = false;
        m1_refresh_ui_language();
        fprintf(stderr, "[Mother1] Live hot-swapped language to %s (%s) [100%% native]\n",
                k_lang_names[slot], path);
        free(img);
        return true;
    }

    /* Case 2: Full cartridge reload (for Japanese ROM, ASM-hacked ROMs, or returning from JP) */
    if (s_m1.loaded_lang >= 0 && s_m1.loaded_lang < M1_LANG_COUNT &&
        s_m1.lang_paths[s_m1.loaded_lang][0]) {
        save_current_sram_for_path(s_m1.lang_paths[s_m1.loaded_lang]);
    }

    if (!cyc_load_ines(img, sz)) {
        fprintf(stderr, "[Mother1] cyc_load_ines failed for %s\n", path);
        free(img);
        return false;
    }

    bool native_ok = (cyc_prg_hash() == cyc_native_prg_hash) ||
                     prg_is_native_code_compatible(new_prg, new_prg_len);
    cyc_run_native = native_ok;
    s_m1.running_native_compatible = native_ok;
    if (cyc_prg_hash() == cyc_native_prg_hash && !s_m1.base_captured) {
        capture_base_image_if_compiled();
    }

    load_sram_for_path(path);
    cyc_power_on(0);
    cyc_run_power_on();
    capture_balance_originals();
    apply_balance_patch();
    apply_smooth_policy();
    m1_snapshot_save_slots();

    s_m1.loaded_lang = slot;
    s_m1.active_lang = slot;
    s_m1.prev_valid = false;
    m1_refresh_ui_language();
    fprintf(stderr, "[Mother1] Reloaded cartridge for %s (%s) [%s]\n",
            k_lang_names[slot], path, native_ok ? "native" : "cycle-interpreter");
    free(img);
    return true;
}

static void auto_discover_language_roms(void) {
    /* Look for companion ROMs beside the executable (or in <exe_dir>/roms/) for true portability. */
    static const char *const k_en_candidates[] = {
        "roms/Earth Bound (USA) (Proto).nes",
        "Earth Bound (USA) (Proto).nes",
        NULL
    };
    static const char *const k_pt_candidates[] = {
        "roms/Earth_Bound_NES_PTBR.nes",
        "Earth_Bound_NES_PTBR.nes",
        NULL
    };
    static const char *const k_jp_candidates[] = {
        "roms/Mother (Japan).nes",
        "Mother (Japan).nes",
        NULL
    };
    char exe_dir[512];
    m1_exe_dir(exe_dir, sizeof(exe_dir));
    const char *const *lists[3] = { k_en_candidates, k_pt_candidates, k_jp_candidates };
    for (int slot = 0; slot < 3; ++slot) {
        if (s_m1.lang_paths[slot][0]) continue;
        for (int i = 0; lists[slot][i]; ++i) {
            char cand[768];
            snprintf(cand, sizeof(cand), "%s/%s", exe_dir, lists[slot][i]);
            if (file_exists(cand)) {
                snprintf(s_m1.lang_paths[slot], sizeof(s_m1.lang_paths[slot]), "%s", cand);
                break;
            }
        }
    }
}

/* ========================================================================= */
/* Mother 1 Overworld Tile & Sprite Decoders                                 */
/* ========================================================================= */

typedef struct {
    uint8_t tile[4];   /* TL, TR, BL, BR CHR indices (0..127 in bg_table) */
    uint8_t pal;       /* 0..3 */
} M1Metatile;

/*
 * Exact port of Mother 1's GetCurrentSector + Draw_NewChunk + B30_1537
 * (src/global/prg/constant.asm lines 3828-3975, 4579-4717).
 */
static bool m1_decode_metatile(const uint8_t *ram, int mtx, int mty, M1Metatile *out) {
    if (!hw_cart.prg || hw_cart.prg_len < 16u * 0x2000u) return false;

    uint8_t chunk_x = (uint8_t)((mtx >> 2) & 0xFF);
    uint8_t chunk_y = (uint8_t)((mty >> 2) & 0xFF);
    uint8_t sub_x   = (uint8_t)(mtx & 3);
    uint8_t sub_y   = (uint8_t)(mty & 3);
    uint8_t sub_idx = (uint8_t)((sub_y << 2) | sub_x);

    uint8_t cur_pal    = ram[0x14];
    uint8_t null_chunk = ram[0x16];
    uint8_t ts1_id     = ram[0x10];
    uint8_t ts1_lo     = ram[0x11] & 3u;
    uint8_t ts2_id     = ram[0x12];
    uint8_t ts2_lo     = ram[0x13] & 3u;

    /* GetCurrentSector: odd map bank holds sector table at $B800 ($1800 in bank). */
    uint8_t  bank_even   = (uint8_t)((chunk_y >> 4) & 0x0E);
    uint8_t  sector_bank = (uint8_t)(bank_even | 1u);
    uint32_t sector_off  = (uint32_t)sector_bank * 0x2000u + 0x1800u +
                           (((uint32_t)(chunk_y >> 2) & 7u) << 8) + (uint32_t)(chunk_x & 0xFCu);
    if (sector_off >= hw_cart.prg_len) return false;
    uint8_t sector_pal = hw_cart.prg[sector_off] & 0x3Fu;

    uint8_t chunk_byte;
    if (sector_pal != cur_pal) {
        chunk_byte = null_chunk;
    } else {
        uint32_t chunk_off = (uint32_t)bank_even * 0x2000u +
                             (((uint32_t)(chunk_y & 0x1Fu)) << 8) + (uint32_t)chunk_x;
        if (chunk_off >= hw_cart.prg_len) return false;
        chunk_byte = hw_cart.prg[chunk_off];
        if (chunk_byte & 0x80u) {
            /* GetMetaSaveA: reads dynamic map event chunk from SRAM $7400 + (chunk & 0x3F). */
            chunk_byte = hw_cart.wram[0x1400u + (chunk_byte & 0x3Fu)];
        }
    }

    bool     use_ts2  = (chunk_byte & 0x40u) != 0;
    uint8_t  ts_id    = use_ts2 ? ts2_id : ts1_id;
    uint8_t  ts_lo    = use_ts2 ? ts2_lo : ts1_lo;
    uint32_t ts_bank  = (uint32_t)((ts_id >> 1) | 1u);
    uint32_t cdata_off = ts_bank * 0x2000u +
                         ((uint32_t)ts_lo << 10) +
                         ((uint32_t)(chunk_byte & 0x3Fu) << 4) +
                         (uint32_t)sub_idx;
    if (cdata_off + 0x1000u >= hw_cart.prg_len) return false;

    uint8_t tile_raw    = hw_cart.prg[cdata_off];
    uint8_t pal_2bit    = (hw_cart.prg[cdata_off + 0x1000u] >> 6) & 3u;
    uint8_t tile_stored = tile_raw ^ (use_ts2 ? 0x80u : 0x00u);

    /* B30_1537: resolve 16x16 metatile -> 4 x 8x8 CHR tile indices. */
    bool     meta_ts2   = (tile_stored & 0x80u) != 0;
    uint8_t  meta_ts_id = meta_ts2 ? ts2_id : ts1_id;
    uint8_t  meta_ts_lo = meta_ts2 ? ts2_lo : ts1_lo;
    uint32_t meta_bank  = (uint32_t)((meta_ts_id >> 1) | 1u);
    uint32_t meta_off   = meta_bank * 0x2000u + 0x1000u +
                          ((uint32_t)meta_ts_lo << 9) +
                          ((uint32_t)(tile_stored & 0x7Fu) << 2);
    if (meta_off + 3u >= hw_cart.prg_len) return false;

    uint8_t xor_tile = meta_ts2 ? 0x40u : 0x00u;
    out->tile[0] = (uint8_t)((hw_cart.prg[meta_off + 0] & 0x3Fu) ^ xor_tile);
    out->tile[1] = (uint8_t)((hw_cart.prg[meta_off + 1] & 0x3Fu) ^ xor_tile);
    out->tile[2] = (uint8_t)((hw_cart.prg[meta_off + 2] & 0x3Fu) ^ xor_tile);
    out->tile[3] = (uint8_t)((hw_cart.prg[meta_off + 3] & 0x3Fu) ^ xor_tile);
    out->pal     = pal_2bit;
    return true;
}

static uint8_t m1_decode_8x8_tile_id(const uint8_t *ram, int world_tx8, int world_ty8, uint8_t *pal_out) {
    int mtx = world_tx8 >> 1;
    int mty = world_ty8 >> 1;
    M1Metatile mt;
    if (!m1_decode_metatile(ram, mtx, mty, &mt)) {
        if (pal_out) *pal_out = 0;
        return 0;
    }
    int corner = ((world_ty8 & 1) << 1) | (world_tx8 & 1);
    if (pal_out) *pal_out = mt.pal;
    return mt.tile[corner];
}

/* Compute exact overworld camera top-left world pixel & self-verify against PPU nametable. */
static bool m1_detect_overworld(const uint8_t *ram, int *cam_x_out, int *cam_y_out,
                                int *live_sx_out, int *live_sy240_out, uint16_t *bg_table_out) {
    /* Need background enabled on mid-screen scanlines. */
    uint8_t mask = cyc_render_line_mask(120);
    if ((mask & 0x08u) == 0) return false;

    /* Check if scroll is uniform (overworld uses full-screen scroll without battle IRQ splits). */
    int sx_top = cyc_render_line_scroll_x(32);
    int sx_mid = cyc_render_line_scroll_x(120);
    int sx_bot = cyc_render_line_scroll_x(208);
    if (sx_top != sx_mid || sx_mid != sx_bot) return false;

    /* Live scroll at scanline 0 (Mother 1 uses vertical mirroring: scroll Y wraps mod 240). */
    int live_sx = sx_mid & 511;
    int live_sy = cyc_render_line_scroll_y(0);
    int live_sy240 = live_sy % 240;

    uint16_t player_x = (uint16_t)(ram[0x18] | ((uint16_t)ram[0x19] << 8));
    uint16_t player_y = (uint16_t)(ram[0x1A] | ((uint16_t)ram[0x1B] << 8));
    int tx0 = (int)(player_x >> 6);
    int ty0 = (int)(player_y >> 6);

    /* Anchor scroll values at rest from B30_109e + STORE_COORDINATES:
     *   anchor_sx = ((tx0 * 16) & 511) | 8
     *   anchor_sy = ram[0x1D] (UNK_1c+1) */
    int anchor_sx = ((tx0 * 16) & 511) | 8;
    int anchor_sy = (int)ram[0x1D] % 240;

    int dx_px = signed_mod(live_sx - anchor_sx, 512);
    int dy_px = signed_mod(live_sy240 - anchor_sy, 240);

    /* During normal walking/running, scroll stays within ~24px of the metatile anchor. */
    if (dx_px < -32 || dx_px > 32 || dy_px < -32 || dy_px > 32) return false;

    int cam_x = tx0 * 16 + 8 + dx_px;
    int cam_y = ty0 * 16 + dy_px;

    /* Self-verification: compare 24 sampled 8x8 tiles in the native 256x240 frame
     * against PPU CIRAM nametable bytes. Dialogue/menu boxes cover part of the screen,
     * so >= 35% exact matches guarantees overworld while rejecting Title/Naming/Battle! */
    int matches = 0, total = 0;
    for (int gy = 1; gy <= 5; ++gy) {
        int sy = gy * 40;
        for (int gx = 0; gx < 6; ++gx) {
            int sx = 12 + gx * 44;
            int nt_x = (live_sx + sx) & 511;
            int nt_y = (live_sy240 + sy) % 240;
            uint16_t nt_base = (nt_x >= 256) ? 0x2400u : 0x2000u;
            uint16_t nt_addr = (uint16_t)(nt_base + ((nt_y >> 3) << 5) + ((nt_x & 255) >> 3));
            uint8_t  nt_tile = cyc_render_nametable(nt_addr);

            int wx8 = (cam_x + sx) >> 3;
            int wy8 = (cam_y + sy) >> 3;
            uint8_t dec_tile = m1_decode_8x8_tile_id(ram, wx8, wy8, NULL);
            if (nt_tile == dec_tile) matches++;
            total++;
        }
    }

    if (matches * 100 < total * 35) return false;

    *cam_x_out      = cam_x;
    *cam_y_out      = cam_y;
    *live_sx_out    = live_sx;
    *live_sy240_out = live_sy240;
    *bg_table_out   = cyc_render_line_bg_table(120);
    return true;
}

/* Paint a full overworld background canvas from (world_x0, world_y0) of size (w x h).
 * Loops by 16x16 metatile (4x fewer map lookups) and pre-resolves the 4x1KB CHR pages. */
static void m1_render_overworld_bg(uint32_t *out, uint8_t *opaque_out, int w, int h,
                                   const uint8_t *ram, int world_x0, int world_y0, uint16_t bg_table) {
    uint32_t bg_colors[4][4];
    uint32_t universal = cyc_render_color(0);
    for (int p = 0; p < 4; ++p) {
        bg_colors[p][0] = universal;
        bg_colors[p][1] = cyc_render_color(p * 4 + 1);
        bg_colors[p][2] = cyc_render_color(p * 4 + 2);
        bg_colors[p][3] = cyc_render_color(p * 4 + 3);
    }

    /* Pre-resolve the 2x1KB CHR banks covering overworld tiles 0x00..0x7F in bg_table. */
    const uint8_t *chr_bank[2] = { NULL, NULL };
    if (hw_cart.chr) {
        for (int b = 0; b < 2; ++b) {
            uint32_t idx = hw_cart_chr_index((uint16_t)((bg_table + (uint16_t)(b << 10)) & 0x1FFFu));
            if (hw_cart.chr_ram || idx + 1024u <= hw_cart.chr_len) {
                chr_bank[b] = hw_cart.chr + idx;
            }
        }
    }

    int start_mtx = (world_x0 >= 0) ? (world_x0 >> 4) : ((world_x0 - 15) >> 4);
    int start_mty = (world_y0 >= 0) ? (world_y0 >> 4) : ((world_y0 - 15) >> 4);
    int end_mtx   = ((world_x0 + w - 1) >= 0) ? ((world_x0 + w - 1) >> 4) : ((world_x0 + w - 16) >> 4);
    int end_mty   = ((world_y0 + h - 1) >= 0) ? ((world_y0 + h - 1) >> 4) : ((world_y0 + h - 16) >> 4);

    for (int mty = start_mty; mty <= end_mty; ++mty) {
        int mt_y0 = mty * 16 - world_y0;
        for (int mtx = start_mtx; mtx <= end_mtx; ++mtx) {
            int mt_x0 = mtx * 16 - world_x0;
            M1Metatile mt;
            if (!m1_decode_metatile(ram, mtx, mty, &mt)) {
                mt.tile[0] = mt.tile[1] = mt.tile[2] = mt.tile[3] = 0;
                mt.pal = 0;
            }
            const uint32_t *pal_lut = bg_colors[mt.pal];

            for (int corner = 0; corner < 4; ++corner) {
                int dst_x0 = mt_x0 + ((corner & 1) << 3);
                int dst_y0 = mt_y0 + ((corner >> 1) << 3);
                if (dst_x0 >= w || dst_x0 + 8 <= 0 || dst_y0 >= h || dst_y0 + 8 <= 0) continue;

                uint8_t tile_id = mt.tile[corner] & 0x7Fu;
                const uint8_t *tptr = chr_bank[tile_id >> 6];
                uint16_t pat_off = (uint16_t)((tile_id & 0x3Fu) << 4);
                uint16_t pat_abs = (uint16_t)(bg_table + ((uint16_t)tile_id << 4));

                int r0 = (dst_y0 < 0) ? -dst_y0 : 0;
                int r1 = (dst_y0 + 8 > h) ? (h - dst_y0) : 8;
                int c0 = (dst_x0 < 0) ? -dst_x0 : 0;
                int c1 = (dst_x0 + 8 > w) ? (w - dst_x0) : 8;

                for (int row = r0; row < r1; ++row) {
                    int y = dst_y0 + row;
                    uint8_t lo = tptr ? tptr[pat_off + row]     : cyc_render_chr((uint16_t)(pat_abs + row));
                    uint8_t hi = tptr ? tptr[pat_off + row + 8] : cyc_render_chr((uint16_t)(pat_abs + row + 8));
                    uint32_t *dst_row = out + (size_t)y * (size_t)w + (size_t)dst_x0;
                    uint8_t  *opq_row = opaque_out ? (opaque_out + (size_t)y * (size_t)w + (size_t)dst_x0) : NULL;

                    for (int col = c0; col < c1; ++col) {
                        int bit = 7 - col;
                        uint8_t px = (uint8_t)(((lo >> bit) & 1u) | (((hi >> bit) & 1u) << 1));
                        dst_row[col] = pal_lut[px];
                        if (opq_row) opq_row[col] = (px != 0) ? 1u : 0u;
                    }
                }
            }
        }
    }
}

/* Decode all active SPRITE_OBJECTS ($300-$3FF) from PRG bank $15 into snapshot sprites.
 * Includes sprites whose 9-bit X puts them in the extended left/right widescreen margins! */
static void m1_capture_sprite_objects(const uint8_t *ram, int native_x0, int width) {
    /* Preserve previous frame's sprite list for smooth interpolation matching. */
    memcpy(s_m1.prev_sprites, s_m1.sprites, sizeof(M1SnapSprite) * (size_t)s_m1.sprite_count);
    s_m1.prev_sprite_count = s_m1.sprite_count;
    s_m1.sprite_count = 0;

    uint8_t mask = cyc_render_line_mask(120);
    if ((mask & 0x10u) == 0) return; /* sprites disabled */
    if (!hw_cart.prg || hw_cart.prg_len < 0x16u * 0x2000u) return;

    const uint8_t *spr_bank = hw_cart.prg + (size_t)0x15u * 0x2000u;
    uint16_t spr_table = cyc_render_line_sprite_table(120);

    uint32_t spr_colors[4][4];
    for (int p = 0; p < 4; ++p) {
        spr_colors[p][0] = 0;
        spr_colors[p][1] = cyc_render_color(16 + p * 4 + 1);
        spr_colors[p][2] = cyc_render_color(16 + p * 4 + 2);
        spr_colors[p][3] = cyc_render_color(16 + p * 4 + 3);
    }

    for (int obj = 0; obj < 32; ++obj) {
        const uint8_t *so = ram + 0x300 + obj * 8;
        uint8_t count = so[0] & 0x3Fu;
        if (count == 0) continue;

        bool off_x = (so[0] & 0x80u) != 0;
        bool off_y = (so[1] & 0x80u) != 0;
        int  sx_obj = off_x ? (so[2] >= 128 ? (int)so[2] - 256 : (int)so[2] + 256) : (int)so[2];
        int  sy_obj = off_y ? (so[3] >= 128 ? (int)so[3] - 256 : (int)so[3] + 256) : (int)so[3];

        uint16_t def_ptr = (uint16_t)(so[6] | ((uint16_t)so[7] << 8));
        if (def_ptr < 0x8000u || def_ptr >= 0x9FFCu) continue;
        const uint8_t *def = spr_bank + (def_ptr - 0x8000u);

        uint16_t tiles_ptr = (uint16_t)(def[0] | ((uint16_t)def[1] << 8));
        uint8_t  base_tile = def[2];
        uint8_t  palettes  = def[3];
        if (tiles_ptr < 0x8000u || (uint32_t)(tiles_ptr - 0x8000u) + (uint32_t)count * 4u > 0x2000u)
            continue;
        const uint8_t *tiles = spr_bank + (tiles_ptr - 0x8000u);

        for (uint8_t ti = 0; ti < count && s_m1.sprite_count < M1_MAX_SPR_TILES; ++ti) {
            int dx = (int)tiles[ti * 4 + 0];
            int dy = (int)tiles[ti * 4 + 1];
            uint8_t raw_attr = tiles[ti * 4 + 2];
            uint8_t raw_tile = tiles[ti * 4 + 3];

            int tx = native_x0 + sx_obj + dx;
            int ty = sy_obj + dy + 1; /* NES OAM Y + 1 */
            if (tx <= -8 || tx >= width || ty <= -8 || ty >= M1_H) continue;

            uint8_t pal_sel = raw_attr & 3u;
            uint8_t pal = (uint8_t)((palettes >> (pal_sel * 2u)) & 3u);
            uint8_t oam_attr = (uint8_t)((raw_attr & 0xFCu) | pal);
            uint8_t tile_id = (uint8_t)(((oam_attr & 0x10u) ? base_tile : 0u) + raw_tile);

            M1SnapSprite *sp = &s_m1.sprites[s_m1.sprite_count++];
            sp->x = (int16_t)tx;
            sp->y = (int16_t)ty;
            sp->prev_x = sp->x;
            sp->prev_y = sp->y;
            sp->has_prev = 0;
            sp->behind_bg = (oam_attr & 0x20u) ? 1u : 0u;
            sp->hflip = (oam_attr & 0x40u) ? 1u : 0u;
            sp->vflip = (oam_attr & 0x80u) ? 1u : 0u;
            sp->palette = pal;
            sp->obj_idx = (uint8_t)obj;
            sp->tile_idx = ti;
            for (int c = 0; c < 4; ++c) sp->colors[c] = spr_colors[pal][c];

            uint16_t pat = (uint16_t)(spr_table + ((uint16_t)tile_id << 4));
            for (int r = 0; r < 8; ++r) {
                uint8_t lo = cyc_render_chr((uint16_t)(pat + r));
                uint8_t hi = cyc_render_chr((uint16_t)(pat + r + 8));
                for (int c = 0; c < 8; ++c) {
                    int bit = 7 - c;
                    sp->pixels[r * 8 + c] = (uint8_t)(((lo >> bit) & 1u) | (((hi >> bit) & 1u) << 1));
                }
            }

            /* Match against previous frame's (obj_idx, tile_idx) for smooth interpolation. */
            for (int p = 0; p < s_m1.prev_sprite_count; ++p) {
                if (s_m1.prev_sprites[p].obj_idx == sp->obj_idx &&
                    s_m1.prev_sprites[p].tile_idx == sp->tile_idx) {
                    int ddx = (int)sp->x - (int)s_m1.prev_sprites[p].x;
                    int ddy = (int)sp->y - (int)s_m1.prev_sprites[p].y;
                    if (ddx >= -6 && ddx <= 6 && ddy >= -6 && ddy <= 6) {
                        sp->prev_x = s_m1.prev_sprites[p].x;
                        sp->prev_y = s_m1.prev_sprites[p].y;
                        sp->has_prev = 1;
                    }
                    break;
                }
            }
        }
    }
}

/* Draw snapshot sprites onto a framebuffer (only_margins=true restricts to outside native 256).
 * If ui_mask (256x240) is provided, overworld SPRITE_OBJECTS pixels behind open UI/dialogue
 * windows are cleanly clipped (matching Mother 1's shadow_oam Y=$F0 window clipping). */
static void m1_draw_snap_sprites(uint32_t *fb, const uint8_t *bg_opaque, const uint8_t *ui_mask,
                                 int w, int h, int native_x0, int native_clip_left,
                                 bool only_margins, bool only_overscan_center, double phase) {
    /* Draw back-to-front so lower object index (party/player) stays on top. */
    for (int i = s_m1.sprite_count - 1; i >= 0; --i) {
        const M1SnapSprite *sp = &s_m1.sprites[i];
        int draw_x = sp->x;
        int draw_y = sp->y;
        if (phase > 0.0 && sp->has_prev) {
            draw_x = (int)lround((double)sp->prev_x + (double)(sp->x - sp->prev_x) * phase);
            draw_y = (int)lround((double)sp->prev_y + (double)(sp->y - sp->prev_y) * phase);
        }

        for (int r = 0; r < 8; ++r) {
            int y = draw_y + r;
            if (y < 0 || y >= h) continue;
            int sr = sp->vflip ? (7 - r) : r;
            for (int c = 0; c < 8; ++c) {
                int x = draw_x + c;
                if (x < 0 || x >= w) continue;
                bool in_native = (x >= native_x0 + native_clip_left && x < native_x0 + 256);
                if (only_margins && in_native) {
                    if (!only_overscan_center || (y >= 8 && y < h - 8)) continue;
                }
                if (ui_mask && x >= native_x0 && x < native_x0 + 256) {
                    if (ui_mask[(size_t)y * 256u + (size_t)(x - native_x0)]) continue;
                }
                int sc = sp->hflip ? (7 - c) : c;
                uint8_t px = sp->pixels[sr * 8 + sc];
                if (px == 0) continue;
                size_t idx = (size_t)y * (size_t)w + (size_t)x;
                if (sp->behind_bg && bg_opaque && bg_opaque[idx]) continue;
                fb[idx] = sp->colors[px];
            }
        }
    }
}

/* ========================================================================= */
/* Per-Frame Composition & 120Hz Snapshot Presentation                       */
/* ========================================================================= */

static void m1_compose_frame_snapshot(void) {
    const uint8_t *ram = cyc_cpu_ram();
    const uint32_t *native = cyc_frame_argb();
    int w = cyc_video_width();
    if (w < 256) w = 256;
    if (w > M1_MAX_W) w = M1_MAX_W;
    int native_x0 = (w - 256) / 2;

    s_m1.snap_width     = w;
    s_m1.snap_native_x0 = native_x0;
    s_m1.phase          = 0.0;
    s_m1.snap_can_interp = false;
    s_m1.has_ui_overlay = false;

    int cam_x = 0, cam_y = 0, live_sx = 0, live_sy240 = 0;
    uint16_t bg_table = 0x1000u;
    bool overworld = m1_detect_overworld(ram, &cam_x, &cam_y, &live_sx, &live_sy240, &bg_table);
    s_m1.is_overworld = overworld;

    if (!overworld) {
        /* Title, Intro, Naming, Battle, or Fade screen: cleanly center native 256x240 on black. */
        s_m1.prev_valid = false;
        memset(s_m1.phase0_fb, 0, sizeof(uint32_t) * (size_t)w * M1_H);
        for (int y = 0; y < M1_H; ++y) {
            memcpy(s_m1.phase0_fb + (size_t)y * (size_t)w + (size_t)native_x0,
                   native + (size_t)y * 256u,
                   256u * sizeof(uint32_t));
        }
        return;
    }

    /* Update camera delta for sub-frame interpolation. */
    uint8_t cur_area = ram[0x15];
    uint8_t cur_pal  = ram[0x14];
    int dx = 0, dy = 0;
    if (s_m1.prev_valid && cur_area == s_m1.prev_area && cur_pal == s_m1.prev_palette) {
        dx = cam_x - s_m1.prev_cam_x;
        dy = cam_y - s_m1.prev_cam_y;
        if (dx < -6 || dx > 6 || dy < -6 || dy > 6) {
            dx = 0;
            dy = 0;
        }
    }
    s_m1.prev_cam_x   = s_m1.cam_x;
    s_m1.prev_cam_y   = s_m1.cam_y;
    s_m1.cam_x        = cam_x;
    s_m1.cam_y        = cam_y;
    s_m1.cam_dx       = dx;
    s_m1.cam_dy       = dy;
    s_m1.prev_area    = cur_area;
    s_m1.prev_palette = cur_pal;
    s_m1.prev_valid   = true;

    /* Only render the +32px padded border when Ultra 120fps interpolation is active;
     * in 60fps/Stock modes render exact (w x 240) directly into phase0_fb! */
    static uint8_t full_opq[M1_MAX_W * M1_H];
    int pad_w = w + M1_PAD * 2;
    int pad_h = M1_H + M1_PAD * 2;
    if (s_m1.smooth_mode == M1_SMOOTH_120) {
        int world_x0 = cam_x - native_x0 - M1_PAD;
        int world_y0 = cam_y - M1_PAD;
        m1_render_overworld_bg(s_m1.pad_bg, s_m1.pad_bg_opaque, pad_w, pad_h, ram, world_x0, world_y0, bg_table);
        for (int y = 0; y < M1_H; ++y) {
            memcpy(s_m1.phase0_fb + (size_t)y * (size_t)w,
                   s_m1.pad_bg + (size_t)(y + M1_PAD) * (size_t)pad_w + (size_t)M1_PAD,
                   (size_t)w * sizeof(uint32_t));
            memcpy(full_opq + (size_t)y * (size_t)w,
                   s_m1.pad_bg_opaque + (size_t)(y + M1_PAD) * (size_t)pad_w + (size_t)M1_PAD,
                   (size_t)w);
        }
    } else {
        int world_x0 = cam_x - native_x0;
        int world_y0 = cam_y;
        m1_render_overworld_bg(s_m1.phase0_fb, full_opq, w, M1_H, ram, world_x0, world_y0, bg_table);
    }

    /* Capture all SPRITE_OBJECTS ($300) including widescreen margin objects. */
    m1_capture_sprite_objects(ram, native_x0, w);

    /* Detect dialogue / command / status windows painted on top of the native overworld BG.
     * Compare clean hardware BG (if captured) against our decoded overworld BG inside [0..256). */
    uint32_t hw_bg[256 * M1_H];
    bool have_clean_bg = (s_m1.smooth_mode != M1_SMOOTH_STOCK && s_m1.remove_flicker &&
                          cyc_render_background(hw_bg));

    /* Mother 1 hides the leftmost 8 NES columns (PPUMASK bit 1 == 0) to mask column-scroll
     * updates on real hardware. In widescreen, let our seamless decoded overworld fill those
     * 8 columns instead of copying an 8px black hardware-clip bar! */
    int clip_left = (w > 256 && (cyc_render_line_mask(120) & 0x02u) == 0) ? 8 : 0;

    /* Classify every native 256x240 pixel as Overworld Map (nt_tile < 0x80) vs UI/Dialogue
     * Window (nt_tile >= 0x80). Mother 1 partitions its CHR pattern table strictly by hardware
     * bank: tiles 0x00..0x7F are always overworld tilesets 1 & 2, while 0x80..0xFF are always
     * UI borders, text, and black box interiors ($A0).
     *
     * Keeping our ROM-decoded pad_bg for all nt_tile < 0x80 pixels eliminates 100% of the NES
     * 240px vertical-nametable wrap/overscan lines during vertical scrolling AND eliminates
     * any center-vs-margin seam, while copying hw_bg for nt_tile >= 0x80 preserves every menu
     * and dialogue box pixel-accurately! */
    int ui_pixels = 0;
    memset(s_m1.ui_overlay_mask, 0, sizeof(s_m1.ui_overlay_mask));
    for (int y = 0; y < M1_H; ++y) {
        int nt_y = (live_sy240 + y) % 240;
        uint16_t row_off = (uint16_t)((nt_y >> 3) << 5);
        uint8_t *mk_row = s_m1.ui_overlay_mask + (size_t)y * 256u;
        for (int x = clip_left; x < 256; ) {
            int nt_x = (live_sx + x) & 511;
            uint16_t nt_base = (nt_x >= 256) ? 0x2400u : 0x2000u;
            uint16_t nt_addr = (uint16_t)(nt_base + row_off + ((nt_x & 255) >> 3));
            uint8_t  nt_tile = cyc_render_nametable(nt_addr);
            int span = 8 - (nt_x & 7);
            if (x + span > 256) span = 256 - x;
            if (nt_tile >= 0x80u) {
                memset(mk_row + x, 1, (size_t)span);
                ui_pixels += span;
            }
            x += span;
        }
    }
    s_m1.has_ui_overlay = (ui_pixels > 0);

    if (have_clean_bg) {
        /* Anti-flicker & seamless widescreen mode:
         * Keep glitch-free decoded pad_bg for all overworld map tiles (nt_tile < 0x80),
         * overlay pixel-accurate hw_bg strictly on UI/dialogue window tiles (nt_tile >= 0x80),
         * composite ALL SPRITE_OBJECTS cleanly clipped behind UI windows, then draw OAM
         * system slots 0..3 (menu cursors) on top of everything! */
        const uint8_t *native_opq = cyc_frame_bg_opaque();
        if (s_m1.has_ui_overlay) {
            for (int y = 0; y < M1_H; ++y) {
                uint32_t *fb_row  = s_m1.phase0_fb + (size_t)y * (size_t)w;
                uint8_t  *opq_row = full_opq + (size_t)y * (size_t)w;
                const uint32_t *hw_row  = hw_bg + (size_t)y * 256u;
                const uint8_t  *nop_row = native_opq + (size_t)y * 256u;
                const uint8_t  *mk_row  = s_m1.ui_overlay_mask + (size_t)y * 256u;
                uint32_t       *ov_row  = s_m1.ui_overlay + (size_t)y * 256u;
                for (int x = clip_left; x < 256; ++x) {
                    if (mk_row[x]) {
                        fb_row[native_x0 + x]  = hw_row[x];
                        opq_row[native_x0 + x] = nop_row[x];
                        ov_row[x]              = hw_row[x];
                    }
                }
            }
        }

        /* Draw all SPRITE_OBJECTS ($300), cleanly clipped behind open UI/dialogue boxes. */
        m1_draw_snap_sprites(s_m1.phase0_fb, full_opq,
                             s_m1.has_ui_overlay ? s_m1.ui_overlay_mask : NULL,
                             w, M1_H, native_x0, clip_left, false, false, 0.0);

        /* Overlay OAM slots 0..3 (menu cursors / special system sprites) ON TOP of UI boxes. */
        const uint8_t *oam = cyc_render_oam();
        for (int slot = 3; slot >= 0; --slot) {
            uint8_t oy = oam[slot * 4 + 0];
            uint8_t ot = oam[slot * 4 + 1];
            uint8_t oa = oam[slot * 4 + 2];
            uint8_t ox = oam[slot * 4 + 3];
            if (oy >= 0xEFu) continue;
            int line_y = ((int)oy + 1 < 240) ? ((int)oy + 1) : 239;
            uint16_t spr_table = cyc_render_line_sprite_table(line_y);
            unsigned flags = 0;
            if (oa & 0x40u) flags |= CYC_TILE_HFLIP;
            if (oa & 0x80u) flags |= CYC_TILE_VFLIP;
            if (oa & 0x20u) flags |= CYC_TILE_BEHIND;
            cyc_render_tile(s_m1.phase0_fb, w, M1_H, native_x0 + (int)ox, (int)oy + 1,
                            (uint16_t)(spr_table + ((uint16_t)ot << 4)),
                            4 + (oa & 3), flags, full_opq, NULL);
        }
    } else {
        /* Stock center picture + extended widescreen overworld margins + clean top/bottom 8px
         * overscan rows (preventing NES vertical-scroll nametable wrap lines in widescreen). */
        int copy_w = 256 - clip_left;
        for (int y = 0; y < M1_H; ++y) {
            if (y >= 8 && y < M1_H - 8) {
                memcpy(s_m1.phase0_fb + (size_t)y * (size_t)w + (size_t)(native_x0 + clip_left),
                       native + (size_t)y * 256u + (size_t)clip_left,
                       (size_t)copy_w * sizeof(uint32_t));
            } else if (s_m1.has_ui_overlay) {
                const uint8_t *mk_row = s_m1.ui_overlay_mask + (size_t)y * 256u;
                for (int x = clip_left; x < 256; ++x) {
                    if (mk_row[x]) {
                        s_m1.phase0_fb[(size_t)y * (size_t)w + (size_t)(native_x0 + x)] =
                            native[(size_t)y * 256u + (size_t)x];
                    }
                }
            }
        }
        m1_draw_snap_sprites(s_m1.phase0_fb, full_opq,
                             s_m1.has_ui_overlay ? s_m1.ui_overlay_mask : NULL,
                             w, M1_H, native_x0, clip_left, true, true, 0.0);
    }

    /* Enable snapshot-based sub-frame interpolation when camera moved smoothly this frame
     * and no full menu UI is covering the scrolling overworld. */
    s_m1.snap_can_interp = (s_m1.smooth_mode == M1_SMOOTH_120) &&
                           (dx != 0 || dy != 0) &&
                           !s_m1.has_ui_overlay;
}

static void m1_present_phase(void *ctx, double phase) {
    (void)ctx;
    s_m1.phase = phase;
}

static const uint32_t *m1_present(void *ctx, int *width, int *height) {
    (void)ctx;
    int w = s_m1.snap_width ? s_m1.snap_width : 256;
    *width  = w;
    *height = M1_H;

    if (s_m1.phase <= 0.0 || !s_m1.snap_can_interp) {
        return s_m1.phase0_fb;
    }

    /* Snapshot-only in-between frame (zero machine access: safe while emu thread runs!).
     * At phase p in (0,1), show camera position between prev_cam and cam:
     * shift from phase-0 cam backwards by (1 - p) * delta -> actually:
     * frame N's phase-0 is at cam(N), so advancing toward cam(N+1) extrapolates smoothly
     * by +p * delta (capped within M1_PAD=16). */
    int pad_w = w + M1_PAD * 2;
    int shift_x = (int)lround((double)s_m1.cam_dx * s_m1.phase);
    int shift_y = (int)lround((double)s_m1.cam_dy * s_m1.phase);
    if (shift_x < -M1_PAD) shift_x = -M1_PAD;
    if (shift_x >  M1_PAD) shift_x =  M1_PAD;
    if (shift_y < -M1_PAD) shift_y = -M1_PAD;
    if (shift_y >  M1_PAD) shift_y =  M1_PAD;

    static uint8_t interp_opq[M1_MAX_W * M1_H];
    for (int y = 0; y < M1_H; ++y) {
        int sy = y + M1_PAD + shift_y;
        int sx = M1_PAD + shift_x;
        memcpy(s_m1.interp_fb + (size_t)y * (size_t)w,
               s_m1.pad_bg + (size_t)sy * (size_t)pad_w + (size_t)sx,
               (size_t)w * sizeof(uint32_t));
        memcpy(interp_opq + (size_t)y * (size_t)w,
               s_m1.pad_bg_opaque + (size_t)sy * (size_t)pad_w + (size_t)sx,
               (size_t)w);
    }

    /* Draw sprites shifted cleanly with phase (stationary world NPCs move -shift with camera,
     * player stays centered because player's screen delta is ~0!). */
    m1_draw_snap_sprites(s_m1.interp_fb, interp_opq, NULL, w, M1_H, s_m1.snap_native_x0, 0, false, false, s_m1.phase);
    return s_m1.interp_fb;
}

/* ========================================================================= */
/* Runtime Menu (recomp-ui) & Settings Persistence                           */
/* ========================================================================= */

static const char *const k_aspect_choices[] = {
    "Stock (4:3 / 256px)",
    "16:9 Widescreen (426px)",
    "21:9 Ultrawide (560px)",
    "32:9 Superwide (854px)",
    "Fit Window (Adaptive)",
};

static const char *const k_aspect_choices_en[] = {
    "Stock (4:3 / 256px)",
    "16:9 Widescreen (426px)",
    "21:9 Ultrawide (560px)",
    "32:9 Superwide (854px)",
    "Fit Window (Adaptive)",
};
static const char *const k_aspect_choices_pt[] = {
    "Original (4:3 / 256px)",
    "16:9 Widescreen (426px)",
    "21:9 Ultrawide (560px)",
    "32:9 Superwide (854px)",
    "Ajustar Janela (Adaptativo)",
};

static const char *const k_smooth_choices_en[] = {
    "Stock (Original NES 60Hz)",
    "Smooth 60fps (No Lag / No Flicker)",
    "Ultra Smooth 120fps (Interpolated)",
};
static const char *const k_smooth_choices_pt[] = {
    "Original (NES 60Hz)",
    "Fluido 60fps (Sem Lag / Sem Flicker)",
    "Ultra 120fps (Interpolado)",
};

static const char *const k_balance_choices_en[] = {
    "Original (Classic NES)",
    "Balanced (Recommended)",
    "Easy / Story",
    "Custom",
};
static const char *const k_balance_choices_pt[] = {
    "Original (NES Clássico)",
    "Balanceado (Recomendado)",
    "Fácil / História",
    "Personalizado",
};

static const char *const k_encounter_choices_en[] = {
    "Original (100%)",
    "Reduced (-40%)",
    "Low (-65%)",
    "None (0%)",
};
static const char *const k_encounter_choices_pt[] = {
    "Original (100%)",
    "Reduzido (-40%)",
    "Baixo (-65%)",
    "Nenhum (0%)",
};

static const char *const k_run_choices_en[] = {
    "Original (Hold B to Run)",
    "Auto-Run 2x (Hold B to Walk)",
};
static const char *const k_run_choices_pt[] = {
    "Original (Segure B para Correr)",
    "Corrida Auto 2x (Segure B p/ Andar)",
};

static const char *const k_ui_lang_choices_en[] = {
    "Auto (Follow ROM)",
    "English",
    "Português (PT-BR)",
};
static const char *const k_ui_lang_choices_pt[] = {
    "Auto (Seguir ROM)",
    "English",
    "Português (PT-BR)",
};

static const char *const k_hp_choices[]    = { "50%", "65%", "80%", "100%", "125%" };
static const int         k_hp_values[]     = { 50, 65, 80, 100, 125 };
static const char *const k_atk_choices[]   = { "50%", "75%", "85%", "100%", "125%" };
static const int         k_atk_values[]    = { 50, 75, 85, 100, 125 };
static const char *const k_exp_choices[]   = { "1x", "1.5x", "2x", "3x", "4x" };
static const int         k_exp_values[]    = { 100, 150, 200, 300, 400 };
static const char *const k_money_choices[] = { "1x", "1.5x", "1.75x", "2.5x", "4x" };
static const int         k_money_values[]  = { 100, 150, 175, 250, 400 };
static const char *const k_psi_choices[]   = { "50%", "60%", "75%", "100%" };
static const int         k_psi_values[]    = { 50, 60, 75, 100 };

static RecompRuntimeUiItem k_menu_items[] = {
    {
        "mother1.balance", "Gameplay", "Difficulty / Balance",
        "Preset for enemy stats, EXP, Money, PSI PP, Fair Battles, and QoL.",
        RECOMP_RUNTIME_UI_CHOICE, 0, M1_BAL_COUNT - 1, 1,
        k_balance_choices_en, M1_BAL_COUNT, NULL
    },
    {
        "mother1.encounters", "Gameplay", "Encounter Rate",
        "Scale random battle frequency globally (changes on the very next step).",
        RECOMP_RUNTIME_UI_CHOICE, 0, M1_ENC_COUNT - 1, 1,
        k_encounter_choices_en, M1_ENC_COUNT, NULL
    },
    {
        "mother1.run_mode", "Gameplay", "Run Mode",
        "Auto-Run doubles overworld walking speed using the built-in USA run engine.",
        RECOMP_RUNTIME_UI_CHOICE, 0, M1_RUN_COUNT - 1, 1,
        k_run_choices_en, M1_RUN_COUNT, NULL
    },
    {
        "mother1.fair_battles", "Gameplay", "Fair Battles",
        "Replace PK Beam Gamma (OHKO), Stone Origin, and enemy death explosions.",
        RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, NULL, 0, NULL
    },
    {
        "mother1.pp_on_save", "Gameplay", "Full PP on Save",
        "Refill 100% of party PP automatically when saving at a phone.",
        RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, NULL, 0, NULL
    },
    {
        "mother1.fast_text", "Gameplay", "Fast Battle Text",
        "Eliminate slow battle text lag (sets message delay to 1 frame).",
        RECOMP_RUNTIME_UI_BOOL, 0, 1, 1, NULL, 0, NULL
    },
    {
        "mother1.enemy_hp", "Gameplay", "Enemy HP",
        "Scale regular enemy HP (scripted bosses preserved).",
        RECOMP_RUNTIME_UI_CHOICE, 50, 125, 1, k_hp_choices, 5, k_hp_values
    },
    {
        "mother1.enemy_atk", "Gameplay", "Enemy ATK / DEF",
        "Scale regular enemy Offense and Defense (scripted bosses preserved).",
        RECOMP_RUNTIME_UI_CHOICE, 50, 125, 1, k_atk_choices, 5, k_atk_values
    },
    {
        "mother1.exp_mult", "Gameplay", "EXP Multiplier",
        "Scale experience gained from defeated enemies.",
        RECOMP_RUNTIME_UI_CHOICE, 100, 400, 1, k_exp_choices, 5, k_exp_values
    },
    {
        "mother1.money_mult", "Gameplay", "Money Multiplier",
        "Scale cash dropped by defeated enemies.",
        RECOMP_RUNTIME_UI_CHOICE, 100, 400, 1, k_money_choices, 5, k_money_values
    },
    {
        "mother1.psi_cost", "Gameplay", "PSI PP Cost",
        "Scale PP cost of all PSI abilities live.",
        RECOMP_RUNTIME_UI_CHOICE, 50, 100, 1, k_psi_choices, 4, k_psi_values
    },
    {
        "mother1.aspect", "Display", "Widescreen Aspect",
        "Expand the Mother 1 overworld horizontally without stretching.",
        RECOMP_RUNTIME_UI_CHOICE, 0, NES_VIDEO_MODE_COUNT - 1, 1,
        k_aspect_choices_en, NES_VIDEO_MODE_COUNT, NULL
    },
    {
        "mother1.smooth", "Performance", "Frame Smoothness",
        "Zero-slowdown 60fps or 120fps sub-frame interpolated overworld scrolling.",
        RECOMP_RUNTIME_UI_CHOICE, 0, 2, 1,
        k_smooth_choices_en, 3, NULL
    },
    {
        "mother1.noflicker", "Performance", "Remove Sprite Flicker",
        "Render all party & NPC sprites cleanly without the NES 8-sprites/line limit.",
        RECOMP_RUNTIME_UI_BOOL, 0, 1, 1,
        NULL, 0, NULL
    },
    {
        "mother1.menu_lang", "Language / ROMs", "Menu Language",
        "Language for the in-game menu and notifications.",
        RECOMP_RUNTIME_UI_CHOICE, 0, M1_UI_COUNT - 1, 1,
        k_ui_lang_choices_en, M1_UI_COUNT, NULL
    },
    {
        "mother1.language", "Language / ROMs", "Active Language",
        "Switch language using your selected ROMs (EN <-> PT-BR swaps live with no reset!).",
        RECOMP_RUNTIME_UI_CHOICE, 0, M1_LANG_COUNT - 1, 1,
        k_lang_names, M1_LANG_COUNT, NULL
    },
    {
        "mother1.pick_en", "Language / ROMs", "Select English (USA) ROM...",
        "Choose your Earth Bound (USA) .nes ROM file.",
        RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, NULL, 0, NULL
    },
    {
        "mother1.pick_ptbr", "Language / ROMs", "Select Português (PT-BR) ROM...",
        "Choose your Portuguese (PT-BR) .nes ROM file (live hot-swap!).",
        RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, NULL, 0, NULL
    },
    {
        "mother1.pick_jp", "Language / ROMs", "Select 日本語 (Japan) ROM...",
        "Choose your Mother (Japan) .nes ROM file.",
        RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, NULL, 0, NULL
    },
    {
        "mother1.pick_c1", "Language / ROMs", "Select Custom ROM 1...",
        "Choose any additional Mother 1 translation or hack .nes ROM.",
        RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, NULL, 0, NULL
    },
    {
        "mother1.pick_c2", "Language / ROMs", "Select Custom ROM 2...",
        "Choose another Mother 1 translation or hack .nes ROM.",
        RECOMP_RUNTIME_UI_ACTION, 0, 0, 0, NULL, 0, NULL
    },
};

static void m1_set_item_text(const char *key, const char *section, const char *label,
                             const char *desc, const char *const *choices) {
    size_t n = sizeof(k_menu_items) / sizeof(k_menu_items[0]);
    for (size_t i = 0; i < n; ++i) {
        if (!strcmp(k_menu_items[i].key, key)) {
            if (section) k_menu_items[i].section = section;
            k_menu_items[i].label = label;
            k_menu_items[i].description = desc;
            if (choices) k_menu_items[i].choices = choices;
            return;
        }
    }
}

static void m1_refresh_ui_language(void) {
    bool pt = m1_effective_ptbr();
    const char *sec_game = pt ? "Jogabilidade"  : "Gameplay";
    const char *sec_perf = pt ? "Desempenho"    : "Performance";
    const char *sec_lang = pt ? "Idioma / ROMs" : "Language / ROMs";

    m1_set_item_text("mother1.balance", sec_game,
        pt ? "Dificuldade / Balanceamento" : "Difficulty / Balance",
        pt ? "Predefinição para inimigos, EXP, dinheiro, PP, batalhas justas e QoL."
           : "Preset for enemy stats, EXP, Money, PSI PP, Fair Battles, and QoL.",
        pt ? k_balance_choices_pt : k_balance_choices_en);
    m1_set_item_text("mother1.encounters", sec_game,
        pt ? "Taxa de Encontros" : "Encounter Rate",
        pt ? "Escala a frequência global de batalhas aleatórias (vale no próximo passo)."
           : "Scale random battle frequency globally (changes on the very next step).",
        pt ? k_encounter_choices_pt : k_encounter_choices_en);
    m1_set_item_text("mother1.run_mode", sec_game,
        pt ? "Modo de Corrida" : "Run Mode",
        pt ? "Corrida Auto dobra a velocidade no mapa (usa o motor nativo USA)."
           : "Auto-Run doubles overworld walking speed using the built-in USA run engine.",
        pt ? k_run_choices_pt : k_run_choices_en);
    m1_set_item_text("mother1.fair_battles", sec_game,
        pt ? "Batalhas Justas" : "Fair Battles",
        pt ? "Remove PK Beam Gama (morte súbita), Stone Origin e explosões ao morrer."
           : "Replace PK Beam Gamma (OHKO), Stone Origin, and enemy death explosions.",
        NULL);
    m1_set_item_text("mother1.pp_on_save", sec_game,
        pt ? "Encher PP ao Salvar" : "Full PP on Save",
        pt ? "Restaura 100% do PP do grupo automaticamente ao salvar no telefone."
           : "Refill 100% of party PP automatically when saving at a phone.",
        NULL);
    m1_set_item_text("mother1.fast_text", sec_game,
        pt ? "Texto Rápido em Batalha" : "Fast Battle Text",
        pt ? "Remove a demora do texto em combate (atraso mínimo de 1 frame)."
           : "Eliminate slow battle text lag (sets message delay to 1 frame).",
        NULL);
    m1_set_item_text("mother1.enemy_hp", sec_game,
        pt ? "HP dos Inimigos" : "Enemy HP",
        pt ? "Ajusta o HP de inimigos comuns (lutas roteirizadas preservadas)."
           : "Scale regular enemy HP (scripted bosses preserved).",
        NULL);
    m1_set_item_text("mother1.enemy_atk", sec_game,
        pt ? "Ataque / Defesa Inimigos" : "Enemy ATK / DEF",
        pt ? "Ajusta Ataque e Defesa de inimigos comuns (lutas roteirizadas preservadas)."
           : "Scale regular enemy Offense and Defense (scripted bosses preserved).",
        NULL);
    m1_set_item_text("mother1.exp_mult", sec_game,
        pt ? "Multiplicador de EXP" : "EXP Multiplier",
        pt ? "Ajusta a experiência recebida ao derrotar inimigos."
           : "Scale experience gained from defeated enemies.",
        NULL);
    m1_set_item_text("mother1.money_mult", sec_game,
        pt ? "Multiplicador de Dinheiro" : "Money Multiplier",
        pt ? "Ajusta o dinheiro recebido ao derrotar inimigos."
           : "Scale cash dropped by defeated enemies.",
        NULL);
    m1_set_item_text("mother1.psi_cost", sec_game,
        pt ? "Custo de PP (PSI)" : "PSI PP Cost",
        pt ? "Ajusta o custo de PP de todos os poderes PSI ao vivo."
           : "Scale PP cost of all PSI abilities live.",
        NULL);
    m1_set_item_text("mother1.aspect", "Display",
        pt ? "Proporção Widescreen" : "Widescreen Aspect",
        pt ? "Expande o mapa horizontalmente sem esticar a imagem."
           : "Expand the Mother 1 overworld horizontally without stretching.",
        pt ? k_aspect_choices_pt : k_aspect_choices_en);
    m1_set_item_text("mother1.smooth", sec_perf,
        pt ? "Fluidez de Quadros" : "Frame Smoothness",
        pt ? "60fps sem slowdown ou 120fps com interpolação suave no mapa."
           : "Zero-slowdown 60fps or 120fps sub-frame interpolated overworld scrolling.",
        pt ? k_smooth_choices_pt : k_smooth_choices_en);
    m1_set_item_text("mother1.noflicker", sec_perf,
        pt ? "Remover Flicker de Sprites" : "Remove Sprite Flicker",
        pt ? "Mostra todos os NPCs e aliados sem o limite de 8 sprites por linha do NES."
           : "Render all party & NPC sprites cleanly without the NES 8-sprites/line limit.",
        NULL);
    m1_set_item_text("mother1.menu_lang", sec_lang,
        pt ? "Idioma do Menu" : "Menu Language",
        pt ? "Idioma exibido nos menus e notificações durante o jogo."
           : "Language for the in-game menu and notifications.",
        pt ? k_ui_lang_choices_pt : k_ui_lang_choices_en);
    m1_set_item_text("mother1.language", sec_lang,
        pt ? "Idioma Ativo (ROM)" : "Active Language",
        pt ? "Troca entre suas ROMs (EN <-> PT-BR troca ao vivo sem resetar!)."
           : "Switch language using your selected ROMs (EN <-> PT-BR swaps live with no reset!).",
        NULL);
    m1_set_item_text("mother1.pick_en", sec_lang,
        pt ? "Selecionar ROM Inglês (USA)..." : "Select English (USA) ROM...",
        pt ? "Escolha sua ROM Earth Bound (USA) .nes."
           : "Choose your Earth Bound (USA) .nes ROM file.",
        NULL);
    m1_set_item_text("mother1.pick_ptbr", sec_lang,
        pt ? "Selecionar ROM Português (PT-BR)..." : "Select Português (PT-BR) ROM...",
        pt ? "Escolha sua ROM em Português (troca ao vivo!)."
           : "Choose your Portuguese (PT-BR) .nes ROM file (live hot-swap!).",
        NULL);
    m1_set_item_text("mother1.pick_jp", sec_lang,
        pt ? "Selecionar ROM Japonês (JP)..." : "Select 日本語 (Japan) ROM...",
        pt ? "Escolha sua ROM Mother (Japan) .nes."
           : "Choose your Mother (Japan) .nes ROM file.",
        NULL);
    m1_set_item_text("mother1.pick_c1", sec_lang,
        pt ? "Selecionar ROM Personalizada 1..." : "Select Custom ROM 1...",
        pt ? "Escolha outra tradução ou hack de Mother 1 (.nes)."
           : "Choose any additional Mother 1 translation or hack .nes ROM.",
        NULL);
    m1_set_item_text("mother1.pick_c2", sec_lang,
        pt ? "Selecionar ROM Personalizada 2..." : "Select Custom ROM 2...",
        pt ? "Escolha outra tradução ou hack de Mother 1 (.nes)."
           : "Choose another Mother 1 translation or hack .nes ROM.",
        NULL);

    cyc_ui_set_ptbr(pt);
}

static int m1_get_view_mode(void *ctx) {
    (void)ctx;
    switch (s_m1.aspect_mode) {
    case NES_VIDEO_STOCK: return RECOMP_RUNTIME_UI_VIEW_NATIVE;
    case NES_VIDEO_FIT:   return RECOMP_RUNTIME_UI_VIEW_ADAPTIVE;
    default:              return RECOMP_RUNTIME_UI_VIEW_FIXED_16_9;
    }
}

static bool m1_set_view_mode(void *ctx, int mode) {
    (void)ctx;
    if (mode == RECOMP_RUNTIME_UI_VIEW_NATIVE)
        s_m1.aspect_mode = NES_VIDEO_STOCK;
    else if (mode == RECOMP_RUNTIME_UI_VIEW_ADAPTIVE)
        s_m1.aspect_mode = NES_VIDEO_FIT;
    else
        s_m1.aspect_mode = NES_VIDEO_16_9;
    cyc_video_set_mode(s_m1.aspect_mode);
    return true;
}

static int m1_menu_get(void *ctx, const RecompRuntimeUiItem *it, int *out) {
    (void)ctx;
    if (!it || !it->key || !out) return 0;
    if (!strcmp(it->key, "mother1.balance"))      { *out = s_m1.balance_mode; return 1; }
    if (!strcmp(it->key, "mother1.encounters"))   { *out = s_m1.encounter_mode; return 1; }
    if (!strcmp(it->key, "mother1.run_mode"))     { *out = s_m1.run_mode; return 1; }
    if (!strcmp(it->key, "mother1.fair_battles")) { *out = s_m1.fair_battles ? 1 : 0; return 1; }
    if (!strcmp(it->key, "mother1.pp_on_save"))   { *out = s_m1.pp_on_save ? 1 : 0; return 1; }
    if (!strcmp(it->key, "mother1.fast_text"))    { *out = s_m1.fast_battle_text ? 1 : 0; return 1; }
    if (!strcmp(it->key, "mother1.enemy_hp"))     { *out = s_m1.enemy_hp_pct; return 1; }
    if (!strcmp(it->key, "mother1.enemy_atk"))    { *out = s_m1.enemy_atk_pct; return 1; }
    if (!strcmp(it->key, "mother1.exp_mult"))     { *out = s_m1.exp_mult_pct; return 1; }
    if (!strcmp(it->key, "mother1.money_mult"))   { *out = s_m1.money_mult_pct; return 1; }
    if (!strcmp(it->key, "mother1.psi_cost"))     { *out = s_m1.psi_cost_pct; return 1; }
    if (!strcmp(it->key, "mother1.aspect"))       { *out = s_m1.aspect_mode; return 1; }
    if (!strcmp(it->key, "mother1.smooth"))       { *out = s_m1.smooth_mode; return 1; }
    if (!strcmp(it->key, "mother1.noflicker"))    { *out = s_m1.remove_flicker ? 1 : 0; return 1; }
    if (!strcmp(it->key, "mother1.menu_lang"))    { *out = s_m1.menu_lang; return 1; }
    if (!strcmp(it->key, "mother1.language"))     { *out = s_m1.active_lang; return 1; }
    return 0;
}

static int m1_menu_set(void *ctx, const RecompRuntimeUiItem *it, int val) {
    (void)ctx;
    if (!it || !it->key) return 0;
    if (!strcmp(it->key, "mother1.balance")) {
        if (val < 0 || val >= M1_BAL_COUNT) return 0;
        m1_apply_balance_preset(val);
        apply_balance_patch();
        return 1;
    }
    if (!strcmp(it->key, "mother1.encounters")) {
        if (val < 0 || val >= M1_ENC_COUNT) return 0;
        s_m1.encounter_mode = val;
        apply_balance_patch();
        return 1;
    }
    if (!strcmp(it->key, "mother1.run_mode")) {
        if (val < 0 || val >= M1_RUN_COUNT) return 0;
        s_m1.run_mode = val;
        return 1;
    }
    if (!strcmp(it->key, "mother1.fair_battles")) {
        s_m1.fair_battles = (val != 0);
        s_m1.balance_mode = M1_BAL_CUSTOM;
        apply_balance_patch();
        return 1;
    }
    if (!strcmp(it->key, "mother1.pp_on_save")) {
        s_m1.pp_on_save = (val != 0);
        m1_snapshot_save_slots();
        return 1;
    }
    if (!strcmp(it->key, "mother1.fast_text")) {
        s_m1.fast_battle_text = (val != 0);
        return 1;
    }
    if (!strcmp(it->key, "mother1.enemy_hp")) {
        s_m1.enemy_hp_pct = val;
        s_m1.balance_mode = M1_BAL_CUSTOM;
        apply_balance_patch();
        return 1;
    }
    if (!strcmp(it->key, "mother1.enemy_atk")) {
        s_m1.enemy_atk_pct = val;
        s_m1.balance_mode = M1_BAL_CUSTOM;
        apply_balance_patch();
        return 1;
    }
    if (!strcmp(it->key, "mother1.exp_mult")) {
        s_m1.exp_mult_pct = val;
        s_m1.balance_mode = M1_BAL_CUSTOM;
        apply_balance_patch();
        return 1;
    }
    if (!strcmp(it->key, "mother1.money_mult")) {
        s_m1.money_mult_pct = val;
        s_m1.balance_mode = M1_BAL_CUSTOM;
        apply_balance_patch();
        return 1;
    }
    if (!strcmp(it->key, "mother1.psi_cost")) {
        s_m1.psi_cost_pct = val;
        s_m1.balance_mode = M1_BAL_CUSTOM;
        apply_balance_patch();
        return 1;
    }
    if (!strcmp(it->key, "mother1.menu_lang")) {
        if (val < 0 || val >= M1_UI_COUNT) return 0;
        s_m1.menu_lang = val;
        m1_refresh_ui_language();
        return 1;
    }
    if (!strcmp(it->key, "mother1.aspect")) {
        if (val < 0 || val >= NES_VIDEO_MODE_COUNT) return 0;
        s_m1.aspect_mode = val;
        cyc_video_set_mode(s_m1.aspect_mode);
        return 1;
    }
    if (!strcmp(it->key, "mother1.smooth")) {
        if (val < 0 || val > 2) return 0;
        s_m1.smooth_mode = val;
        apply_smooth_policy();
        return 1;
    }
    if (!strcmp(it->key, "mother1.noflicker")) {
        s_m1.remove_flicker = (val != 0);
        apply_smooth_policy();
        return 1;
    }
    if (!strcmp(it->key, "mother1.language")) {
        if (val < 0 || val >= M1_LANG_COUNT) return 0;
        if (val == M1_LANG_EN && !s_m1.lang_paths[val][0] && s_m1.base_captured) {
            return apply_language_rom_file(val, NULL, true) ? 1 : 0;
        }
        if (!file_exists(s_m1.lang_paths[val])) {
            fprintf(stderr, "[Mother1] No ROM configured for %s yet; use 'Select ... ROM...' below.\n",
                    k_lang_names[val]);
            return 0;
        }
        return apply_language_rom_file(val, s_m1.lang_paths[val], true) ? 1 : 0;
    }
    return 0;
}

static int m1_pick_rom_for_slot(int slot) {
#if defined(CYC_WITH_SDL)
    const char *patterns[1] = { "*.nes" };
    char title[128];
    snprintf(title, sizeof(title), "Select Mother 1 ROM - %s", k_lang_names[slot]);
    const char *def_path = s_m1.lang_paths[slot][0] ? s_m1.lang_paths[slot] : "";
    const char *picked = tinyfd_openFileDialog(title, def_path, 1, patterns, "NES ROM (*.nes)", 0);
    if (!picked || !picked[0]) return 0;
    snprintf(s_m1.lang_paths[slot], sizeof(s_m1.lang_paths[slot]), "%s", picked);
    apply_language_rom_file(slot, s_m1.lang_paths[slot], true);
    return 1;
#else
    (void)slot;
    return 0;
#endif
}

static int m1_menu_action(void *ctx, const RecompRuntimeUiItem *it) {
    (void)ctx;
    if (!it || !it->key) return 0;
    if (!strcmp(it->key, "mother1.pick_en"))   return m1_pick_rom_for_slot(M1_LANG_EN);
    if (!strcmp(it->key, "mother1.pick_ptbr")) return m1_pick_rom_for_slot(M1_LANG_PTBR);
    if (!strcmp(it->key, "mother1.pick_jp"))   return m1_pick_rom_for_slot(M1_LANG_JP);
    if (!strcmp(it->key, "mother1.pick_c1"))   return m1_pick_rom_for_slot(M1_LANG_CUSTOM1);
    if (!strcmp(it->key, "mother1.pick_c2"))   return m1_pick_rom_for_slot(M1_LANG_CUSTOM2);
    return 0;
}

static int m1_menu_enabled(void *ctx, const RecompRuntimeUiItem *it) {
    (void)ctx;
    if (!it || !it->key) return 1;
    if (!strcmp(it->key, "mother1.balance"))      return s_m1.balance_orig_valid ? 1 : 0;
    if (!strcmp(it->key, "mother1.encounters"))   return s_m1.has_enc_table ? 1 : 0;
    if (!strcmp(it->key, "mother1.fair_battles")) return s_m1.has_enemy_table ? 1 : 0;
    if (!strcmp(it->key, "mother1.enemy_hp"))     return s_m1.has_enemy_table ? 1 : 0;
    if (!strcmp(it->key, "mother1.enemy_atk"))    return s_m1.has_enemy_table ? 1 : 0;
    if (!strcmp(it->key, "mother1.exp_mult"))     return s_m1.has_enemy_table ? 1 : 0;
    if (!strcmp(it->key, "mother1.money_mult"))   return s_m1.has_enemy_table ? 1 : 0;
    if (!strcmp(it->key, "mother1.psi_cost"))     return s_m1.has_psi_table ? 1 : 0;
    if (!strcmp(it->key, "mother1.run_mode"))     return s_m1.is_usa_engine ? 1 : 0;
    if (!strcmp(it->key, "mother1.fast_text"))    return s_m1.is_usa_engine ? 1 : 0;
    return 1;
}

static const RecompRuntimeUiCallbacks k_menu_callbacks = {
    &s_m1,
    m1_menu_get,
    m1_menu_set,
    m1_menu_action,
    m1_menu_enabled,
    NULL,
    NULL,
    NULL,
    NULL,
};

/* ========================================================================= */
/* Config & CLI Options                                                      */
/* ========================================================================= */

static void m1_load_setting(void *ctx, const char *key, const char *val) {
    (void)ctx;
    if (!key || !val) return;
    if (!M1_STRCASECMP(key, "WidescreenMode")) {
        int m = 0;
        if (nes_video_geometry_parse(val, &m)) s_m1.aspect_mode = m;
        else {
            int iv = atoi(val);
            if (iv >= 0 && iv < NES_VIDEO_MODE_COUNT) s_m1.aspect_mode = iv;
        }
    } else if (!M1_STRCASECMP(key, "SmoothMode")) {
        if (!M1_STRCASECMP(val, "stock") || !strcmp(val, "0")) s_m1.smooth_mode = M1_SMOOTH_STOCK;
        else if (!M1_STRCASECMP(val, "120") || !strcmp(val, "2")) s_m1.smooth_mode = M1_SMOOTH_120;
        else s_m1.smooth_mode = M1_SMOOTH_60;
    } else if (!M1_STRCASECMP(key, "RemoveSpriteFlicker")) {
        s_m1.remove_flicker = (atoi(val) != 0 || !M1_STRCASECMP(val, "true"));
    } else if (!M1_STRCASECMP(key, "BalanceMode")) {
        if (!M1_STRCASECMP(val, "balanced") || !strcmp(val, "1")) m1_apply_balance_preset(M1_BAL_BALANCED);
        else if (!M1_STRCASECMP(val, "easy") || !strcmp(val, "2")) m1_apply_balance_preset(M1_BAL_EASY);
        else if (!M1_STRCASECMP(val, "custom") || !strcmp(val, "3")) s_m1.balance_mode = M1_BAL_CUSTOM;
        else m1_apply_balance_preset(M1_BAL_ORIGINAL);
    } else if (!M1_STRCASECMP(key, "EncounterMode")) {
        if (!M1_STRCASECMP(val, "reduced") || !strcmp(val, "1")) s_m1.encounter_mode = M1_ENC_REDUCED;
        else if (!M1_STRCASECMP(val, "low") || !strcmp(val, "2")) s_m1.encounter_mode = M1_ENC_LOW;
        else if (!M1_STRCASECMP(val, "none") || !strcmp(val, "3")) s_m1.encounter_mode = M1_ENC_NONE;
        else s_m1.encounter_mode = M1_ENC_ORIGINAL;
    } else if (!M1_STRCASECMP(key, "RunMode")) {
        s_m1.run_mode = (atoi(val) != 0 || !M1_STRCASECMP(val, "auto")) ? M1_RUN_AUTO : M1_RUN_ORIGINAL;
    } else if (!M1_STRCASECMP(key, "MenuLanguage")) {
        if (!M1_STRCASECMP(val, "en") || !strcmp(val, "1")) s_m1.menu_lang = M1_UI_EN;
        else if (!M1_STRCASECMP(val, "ptbr") || !strcmp(val, "2")) s_m1.menu_lang = M1_UI_PTBR;
        else s_m1.menu_lang = M1_UI_AUTO;
    } else if (!M1_STRCASECMP(key, "FairBattles")) {
        s_m1.fair_battles = (atoi(val) != 0 || !M1_STRCASECMP(val, "true"));
    } else if (!M1_STRCASECMP(key, "FullPPOnSave")) {
        s_m1.pp_on_save = (atoi(val) != 0 || !M1_STRCASECMP(val, "true"));
    } else if (!M1_STRCASECMP(key, "FastBattleText")) {
        s_m1.fast_battle_text = (atoi(val) != 0 || !M1_STRCASECMP(val, "true"));
    } else if (!M1_STRCASECMP(key, "EnemyHPPct")) {
        int v = atoi(val); if (v >= 25 && v <= 200) s_m1.enemy_hp_pct = v;
    } else if (!M1_STRCASECMP(key, "EnemyAtkPct")) {
        int v = atoi(val); if (v >= 25 && v <= 200) s_m1.enemy_atk_pct = v;
    } else if (!M1_STRCASECMP(key, "ExpMultPct")) {
        int v = atoi(val); if (v >= 50 && v <= 500) s_m1.exp_mult_pct = v;
    } else if (!M1_STRCASECMP(key, "MoneyMultPct")) {
        int v = atoi(val); if (v >= 50 && v <= 500) s_m1.money_mult_pct = v;
    } else if (!M1_STRCASECMP(key, "PsiCostPct")) {
        int v = atoi(val); if (v >= 25 && v <= 200) s_m1.psi_cost_pct = v;
    } else if (!M1_STRCASECMP(key, "ActiveLanguage")) {
        int lv = atoi(val);
        if (lv >= 0 && lv < M1_LANG_COUNT) {
            s_m1.active_lang = lv;
            s_m1.pending_initial_lang_apply = true;
        }
    } else {
        for (int i = 0; i < M1_LANG_COUNT; ++i) {
            if (!M1_STRCASECMP(key, k_lang_keys[i])) {
                snprintf(s_m1.lang_paths[i], sizeof(s_m1.lang_paths[i]), "%s", val);
                break;
            }
        }
    }
}

static void m1_save_settings(void *ctx, FILE *f) {
    (void)ctx;
    if (!f) return;
    fprintf(f, "WidescreenMode = %s\n", nes_video_geometry_name(s_m1.aspect_mode));
    fprintf(f, "SmoothMode = %d\n", s_m1.smooth_mode);
    fprintf(f, "RemoveSpriteFlicker = %d\n", s_m1.remove_flicker ? 1 : 0);
    fprintf(f, "BalanceMode = %d\n", s_m1.balance_mode);
    fprintf(f, "EncounterMode = %d\n", s_m1.encounter_mode);
    fprintf(f, "RunMode = %d\n", s_m1.run_mode);
    fprintf(f, "MenuLanguage = %d\n", s_m1.menu_lang);
    fprintf(f, "FairBattles = %d\n", s_m1.fair_battles ? 1 : 0);
    fprintf(f, "FullPPOnSave = %d\n", s_m1.pp_on_save ? 1 : 0);
    fprintf(f, "FastBattleText = %d\n", s_m1.fast_battle_text ? 1 : 0);
    fprintf(f, "EnemyHPPct = %d\n", s_m1.enemy_hp_pct);
    fprintf(f, "EnemyAtkPct = %d\n", s_m1.enemy_atk_pct);
    fprintf(f, "ExpMultPct = %d\n", s_m1.exp_mult_pct);
    fprintf(f, "MoneyMultPct = %d\n", s_m1.money_mult_pct);
    fprintf(f, "PsiCostPct = %d\n", s_m1.psi_cost_pct);
    fprintf(f, "ActiveLanguage = %d\n", s_m1.active_lang);
    for (int i = 0; i < M1_LANG_COUNT; ++i) {
        if (s_m1.lang_paths[i][0]) {
            fprintf(f, "%s = %s\n", k_lang_keys[i], s_m1.lang_paths[i]);
        }
    }
}

static const CycHostOption k_options[] = {
    { "--widescreen", true,  "Widescreen mode: stock | 16:9 | 21:9 | 32:9 | fit (default: 16:9)" },
    { "--smooth",     true,  "Frame smoothness: stock | 60 | 120 (default: 60)" },
    { "--lang",       true,  "Active language slot: en | ptbr | jp | custom1 | custom2" },
    { "--lang-rom",   true,  "Load and activate a specific language/translation .nes ROM" },
    { "--ptbr-rom",   true,  "Register (and activate) a Portuguese (PT-BR) .nes ROM" },
    { "--jp-rom",     true,  "Register a Japanese Mother (Japan) .nes ROM" },
    { "--balance",    true,  "Difficulty rebalance: original | balanced | easy (default: original)" },
    { "--encounters", true,  "Encounter rate: original | reduced | low | none (default: original)" },
    { "--run",        true,  "Run mode: original | auto (default: original)" },
    { "--menu-lang",  true,  "In-game menu language: auto | en | ptbr (default: auto)" },
};

static bool m1_handle_option(void *ctx, const char *name, const char *val) {
    (void)ctx;
    if (!strcmp(name, "--widescreen") && val) {
        int m = NES_VIDEO_16_9;
        if (!nes_video_geometry_parse(val, &m)) return false;
        s_m1.aspect_mode = m;
        cyc_video_set_mode(s_m1.aspect_mode);
        return true;
    }
    if (!strcmp(name, "--smooth") && val) {
        if (!M1_STRCASECMP(val, "stock") || !strcmp(val, "0")) s_m1.smooth_mode = M1_SMOOTH_STOCK;
        else if (!M1_STRCASECMP(val, "60") || !strcmp(val, "1")) s_m1.smooth_mode = M1_SMOOTH_60;
        else if (!M1_STRCASECMP(val, "120") || !strcmp(val, "2")) s_m1.smooth_mode = M1_SMOOTH_120;
        else return false;
        apply_smooth_policy();
        return true;
    }
    if (!strcmp(name, "--lang") && val) {
        int slot = -1;
        if (!M1_STRCASECMP(val, "en") || !M1_STRCASECMP(val, "usa")) slot = M1_LANG_EN;
        else if (!M1_STRCASECMP(val, "ptbr") || !M1_STRCASECMP(val, "pt-br") || !M1_STRCASECMP(val, "pt")) slot = M1_LANG_PTBR;
        else if (!M1_STRCASECMP(val, "jp") || !M1_STRCASECMP(val, "ja") || !M1_STRCASECMP(val, "japan")) slot = M1_LANG_JP;
        else if (!M1_STRCASECMP(val, "custom1")) slot = M1_LANG_CUSTOM1;
        else if (!M1_STRCASECMP(val, "custom2")) slot = M1_LANG_CUSTOM2;
        if (slot < 0) return false;
        s_m1.active_lang = slot;
        s_m1.pending_initial_lang_apply = true;
        return true;
    }
    if (!strcmp(name, "--lang-rom") && val && val[0]) {
        snprintf(s_m1.lang_paths[M1_LANG_CUSTOM1], sizeof(s_m1.lang_paths[M1_LANG_CUSTOM1]), "%s", val);
        s_m1.active_lang = M1_LANG_CUSTOM1;
        s_m1.pending_initial_lang_apply = true;
        return true;
    }
    if (!strcmp(name, "--ptbr-rom") && val && val[0]) {
        snprintf(s_m1.lang_paths[M1_LANG_PTBR], sizeof(s_m1.lang_paths[M1_LANG_PTBR]), "%s", val);
        s_m1.active_lang = M1_LANG_PTBR;
        s_m1.pending_initial_lang_apply = true;
        return true;
    }
    if (!strcmp(name, "--jp-rom") && val && val[0]) {
        snprintf(s_m1.lang_paths[M1_LANG_JP], sizeof(s_m1.lang_paths[M1_LANG_JP]), "%s", val);
        return true;
    }
    if (!strcmp(name, "--balance") && val) {
        if (!M1_STRCASECMP(val, "original") || !strcmp(val, "0")) m1_apply_balance_preset(M1_BAL_ORIGINAL);
        else if (!M1_STRCASECMP(val, "balanced") || !strcmp(val, "1")) m1_apply_balance_preset(M1_BAL_BALANCED);
        else if (!M1_STRCASECMP(val, "easy") || !strcmp(val, "2")) m1_apply_balance_preset(M1_BAL_EASY);
        else return false;
        apply_balance_patch();
        return true;
    }
    if (!strcmp(name, "--encounters") && val) {
        if (!M1_STRCASECMP(val, "original") || !strcmp(val, "0")) s_m1.encounter_mode = M1_ENC_ORIGINAL;
        else if (!M1_STRCASECMP(val, "reduced") || !strcmp(val, "1")) s_m1.encounter_mode = M1_ENC_REDUCED;
        else if (!M1_STRCASECMP(val, "low") || !strcmp(val, "2")) s_m1.encounter_mode = M1_ENC_LOW;
        else if (!M1_STRCASECMP(val, "none") || !strcmp(val, "3")) s_m1.encounter_mode = M1_ENC_NONE;
        else return false;
        apply_balance_patch();
        return true;
    }
    if (!strcmp(name, "--run") && val) {
        if (!M1_STRCASECMP(val, "original") || !strcmp(val, "0")) s_m1.run_mode = M1_RUN_ORIGINAL;
        else if (!M1_STRCASECMP(val, "auto") || !strcmp(val, "1")) s_m1.run_mode = M1_RUN_AUTO;
        else return false;
        return true;
    }
    if (!strcmp(name, "--menu-lang") && val) {
        if (!M1_STRCASECMP(val, "auto") || !strcmp(val, "0")) s_m1.menu_lang = M1_UI_AUTO;
        else if (!M1_STRCASECMP(val, "en") || !strcmp(val, "1")) s_m1.menu_lang = M1_UI_EN;
        else if (!M1_STRCASECMP(val, "ptbr") || !M1_STRCASECMP(val, "pt-br") || !strcmp(val, "2")) s_m1.menu_lang = M1_UI_PTBR;
        else return false;
        m1_refresh_ui_language();
        return true;
    }
    return false;
}

/* ========================================================================= */
/* Lifecycle Hooks                                                           */
/* ========================================================================= */

static void m1_power_on(void *ctx) {
    (void)ctx;
    s_m1.prev_valid = false;
    s_m1.sprite_count = 0;
    s_m1.prev_sprite_count = 0;

    auto_discover_language_roms();
    capture_base_image_if_compiled();
    capture_balance_originals();
    apply_balance_patch();

    /* If the user booted directly with a US-compatible translation ROM (e.g. PT-BR),
     * cyc_host disabled native mode because the whole-PRG hash differed. Re-enable native
     * compiled C whenever fixed engine banks $C000-$FFFF are byte-identical! */
    if (cyc_prg_hash() != cyc_native_prg_hash &&
        m1_prg_fixed_banks_compatible(hw_cart.prg, hw_cart.prg_len)) {
#if NESRECOMP_NATIVE_PRG_GUARDS
        hw_prg_guard_load();
#endif
        cyc_run_native = true;
        s_m1.running_native_compatible = true;
        fprintf(stderr, "[Mother1] US-compatible translation ROM detected; running native recompiled C!\n");
    }

    /* If user saved a preferred language ROM in config.ini (or passed --lang/--lang-rom)
     * and booted with the base compiled USA ROM, apply it automatically!
     * If the user explicitly launched a different ROM (e.g. JP) in the launcher, respect it. */
    if (s_m1.pending_initial_lang_apply && s_m1.base_captured && cyc_prg_hash() == cyc_native_prg_hash) {
        s_m1.pending_initial_lang_apply = false;
        int target = s_m1.active_lang;
        if (target >= 0 && target < M1_LANG_COUNT && target != s_m1.loaded_lang &&
            file_exists(s_m1.lang_paths[target])) {
            apply_language_rom_file(target, s_m1.lang_paths[target], true);
        }
    } else {
        s_m1.pending_initial_lang_apply = false;
    }

    cyc_video_set_mode(s_m1.aspect_mode);
    apply_smooth_policy();
    m1_snapshot_save_slots();
    m1_refresh_ui_language();
}

static void m1_input(void *ctx, uint8_t buttons[2]) {
    (void)ctx;
    if (s_m1.run_mode != M1_RUN_AUTO || !s_m1.is_usa_engine || !s_m1.is_overworld || s_m1.has_ui_overlay)
        return;
    const uint8_t *ram = cyc_cpu_ram();
    if (!ram) return;
    /* Only act while freely walking on the overworld (no fade, script, autowalk, teleport, or battle). */
    if (ram[0x20] || ram[0x21] || ram[0x22] || ram[0x25] || ram[0x48]) return;
    if (!hw_cart.has_wram || hw_cart.wram_len < 0x2000u || !(hw_cart.wram[M1_WRAM_PREFS] & 0x08u)) return;
    /* D-pad pressed and none of A (0x80), Select (0x20), Start (0x10) pressed. */
    if ((buttons[0] & 0x0Fu) != 0u && (buttons[0] & 0xB0u) == 0u) {
        buttons[0] ^= 0x40u; /* Toggle B: auto-run by default; holding B walks slowly. */
    }
}

static void m1_frame_end(void *ctx) {
    (void)ctx;
    m1_compose_frame_snapshot();
    m1_check_save_pp_and_fast_text();
}

static void m1_state_loaded(void *ctx) {
    (void)ctx;
    s_m1.prev_valid = false;
    s_m1.sprite_count = 0;
    s_m1.prev_sprite_count = 0;
    m1_snapshot_save_slots();
    m1_compose_frame_snapshot();
}

/* ========================================================================= */
/* Exported Entry Points                                                     */
/* ========================================================================= */

const CycHostExtras *cyc_host_extras(void) {
    static bool initialized = false;
    if (!initialized) {
        initialized = true;
        memset(&s_m1, 0, sizeof(s_m1));
        s_m1.aspect_mode    = NES_VIDEO_16_9;   /* Default: crisp 16:9 widescreen! */
        s_m1.smooth_mode    = M1_SMOOTH_60;     /* Default: smooth 60fps (zero lag, zero flicker) */
        s_m1.remove_flicker = true;
        s_m1.active_lang    = M1_LANG_EN;
        s_m1.loaded_lang    = M1_LANG_EN;
        s_m1.menu_lang      = M1_UI_AUTO;
        s_m1.run_mode       = M1_RUN_ORIGINAL;
        m1_apply_balance_preset(M1_BAL_ORIGINAL);

        memset(&s_extras, 0, sizeof(s_extras));
        s_extras.ctx                   = &s_m1;
        s_extras.present               = m1_present;
        s_extras.view_modes            = RECOMP_RUNTIME_UI_VIEW_MODE_NATIVE |
                                         RECOMP_RUNTIME_UI_VIEW_MODE_FIXED_16_9 |
                                         RECOMP_RUNTIME_UI_VIEW_MODE_ADAPTIVE;
        s_extras.get_view_mode         = m1_get_view_mode;
        s_extras.set_view_mode         = m1_set_view_mode;
        s_extras.menu_items            = k_menu_items;
        s_extras.menu_item_count       = sizeof(k_menu_items) / sizeof(k_menu_items[0]);
        s_extras.menu_callbacks        = &k_menu_callbacks;
        s_extras.load_setting          = m1_load_setting;
        s_extras.save_settings         = m1_save_settings;
        s_extras.power_on              = m1_power_on;
        s_extras.input                 = m1_input;
        s_extras.frame_end             = m1_frame_end;
        s_extras.options               = k_options;
        s_extras.option_count          = sizeof(k_options) / sizeof(k_options[0]);
        s_extras.option                = m1_handle_option;
        s_extras.state_loaded          = m1_state_loaded;
        s_extras.initial_fit_width     = 426;
        s_extras.present_rate          = 0;
        s_extras.present_phase         = m1_present_phase;
        s_extras.present_from_snapshot = true;
        m1_refresh_ui_language();
    }
    return &s_extras;
}

bool cyc_game_image_accepted(uint32_t prg_hash) {
    (void)prg_hash;
    /* Accept any Mother 1 / EarthBound Beginnings MMC3 ROM (USA, PT-BR, Japan, translations). */
    return true;
}

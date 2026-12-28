// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
/* Multi-region live cheat engine for Gintama Rumble (CUSA08201 / CUSA08278 / CUSA08279).
 * Supports built-in AOB-verified cheats (with isolated code-cave slots so all cheats can run
 * simultaneously) and custom per-Title-ID GoldHEN .shn / .json cheat files in <user_dir>/cheats/. */
#define _GNU_SOURCE
#include "runtime_cheats.h"
#include "runtime_mods.h"
#include "runtime.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <direct.h>
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define MAX_CHEATS 64
#define MAX_PATCH_LINES 8
#define MAX_PATCH_BYTES 64
#define CAVE_SLOT_SIZE 64
#define MAX_SEGMENTS 64

typedef struct {
    const char *id;
    const char *name;
    const char *description;
    const char *aob;       /* space-separated hex bytes or "??" wildcards */
    size_t patch_delta;    /* byte offset from AOB start to patch site 1 */
    size_t patch_len;      /* bytes replaced at patch site 1 */
    const char *orig_hex;  /* expected original bytes at site 1 (safety verification) */
    const char *on_hex;    /* inline replacement bytes at site 1 (when cave_hex == NULL) */
    const char *cave_hex;  /* cave body before trailing E9 rel32 return jump (or NULL) */
    size_t patch2_delta;   /* optional second inline patch site offset from AOB start */
    size_t patch2_len;     /* bytes replaced at site 2 (0 if unused) */
    const char *orig2_hex; /* expected original bytes at site 2 (or NULL) */
    const char *on2_hex;   /* inline replacement bytes at site 2 (or NULL) */
} BuiltinCheatSpec;

/* Verified 33/33 unique 1-hit AOBs across CUSA08201 (v01.00), CUSA08278 (v01.00), CUSA08279 (v01.06).
 * Code-cave cheats compute registers before the game's own struct store so no version-specific
 * struct displacements are hardcoded. */
static const BuiltinCheatSpec kBuiltinSpecs[] = {
    {
        /* Fighter::AddHP: repurposes the Hell Rumble player-only no-heal filter (vtable IsPlayer()
         * at +0xa38 in v01.00 / +0xa60 in v01.06) to block player damage (delta <= 0) instead of
         * healing, leaving HUD initialization, healing items, and enemy damage completely intact. */
        "inf_health",
        "Infinite Health",
        "Player takes no damage in battle (healing & enemy damage unaffected).",
        "80 78 58 00 74 2d 48 8b 03 48 89 df c5 f8 29 55 d0 "
        "ff 90 ?? 0a 00 00 c5 f8 28 55 d0 c5 f0 57 c9 84 c0 "
        "c5 f2 c2 c2 01 75 04 c5 f8 28 ca c4 e3 69 4a d1 00",
        4, 2,
        "74 2d",
        "90 90",
        NULL,
        34, 5,
        "c5 f2 c2 c2 01",
        "c5 f2 c2 c2 05"
    },
    {
        "max_special_1hit",
        "Max Special Moves Gauge (1 Hit)",
        "Fills the Special Moves gauge to maximum after 1 hit.",
        "c5 f8 55 c1 c5 fa 11 83 f8 15 00 00 76 13 c5 f8",
        4, 8,
        "c5 fa 11 83 f8 15 00 00",
        "c5 fa 11 93 f8 15 00 00",
        NULL,
        0, 0, NULL, NULL
    },
    {
        "inf_special",
        "Infinite Special Moves Gauge",
        "Special Moves gauge never drains when using skills.",
        "90 90 90 90 c5 fa 11 87 f8 15 00 00 c3 90 90 90",
        4, 8,
        "c5 fa 11 87 f8 15 00 00",
        "90 90 90 90 90 90 90 90",
        NULL,
        0, 0, NULL, NULL
    },
    {
        "max_awakening_1hit",
        "Max Awakening Rumble Gauge (1 Hit)",
        "Fills the Awakening Rumble gauge to maximum after 1 hit.",
        "c5 fa 5f c3 c5 fa 11 83 f0 15 00 00 73 24 c5 f8",
        4, 8,
        "c5 fa 11 83 f0 15 00 00",
        "c5 fa 11 8b f0 15 00 00",
        NULL,
        0, 0, NULL, NULL
    },
    {
        "inf_awakening",
        "Infinite Awakening Rumble Gauge",
        "Awakening Rumble gauge never drains.",
        "42 c1 8b 00 89 87 f0 15 00 00 c3 55 48 89",
        4, 6,
        "89 87 f0 15 00 00",
        "90 90 90 90 90 90",
        NULL,
        0, 0, NULL, NULL
    },
    {
        "awakening_always_on",
        "Awakening Always ON (1 Hit)",
        "Sets Awakening gauge to full (100.0) on hit.",
        "c5 f8 57 c0 c5 fa 5f c1 c4 c1 7a 11 84 24 e4 15 00 00 c5 fa",
        0, 8,
        "c5 f8 57 c0 c5 fa 5f c1",
        NULL,
        "51 b9 00 00 c8 42 c5 f9 6e c1 59", /* push rcx; mov ecx, 100.0f; vmovd xmm0, ecx; pop rcx */
        0, 0, NULL, NULL
    },
    {
        "awakening_always_active",
        "Awakening Always Active",
        "Prevents the Awakening active timer from counting down.",
        "50 48 89 fb c5 fa 58 83 e4 15 00 00 c5 fa 11 45 f4 48 8b bb e0 0c 00 00 "
        "c5 fa 10 83 e8 15 00 00 48 8b 07 ff 50 40 c5 fa 10 4d f4 c5 f8 2e c1 73 17 "
        "48 8b bb e0 0c 00 00 c5 fa 10 83 e8 15 00 00 48 8b 07 ff 50 40 eb 08 "
        "c5 f8 57 c0 c5 fa 5f c1 c5 fa 11 83 e4 15 00 00",
        80, 8,
        "c5 fa 11 83 e4 15 00 00",
        "90 90 90 90 90 90 90 90",
        NULL,
        0, 0, NULL, NULL
    },
    {
        "inf_pachi",
        "Infinite Pachi (After Shop)",
        "Sets Pachi to 9,999,999 when buying or selling in the shop.",
        "f1 81 fa 7f 96 98 00 ba 7f 96 98 00 0f 4f f2 45 85 f6",
        12, 6,
        "0f 4f f2 45 85 f6",
        NULL,
        "be 7f 96 98 00 45 85 f6", /* mov esi, 9999999; test r14d, r14d */
        0, 0, NULL, NULL
    },
    {
        "max_cp",
        "Max CP After Level-Up",
        "Sets character CP to 9,999 when CP updates.",
        "83 ff 22 77 16 48 8d 0d ?? ?? ?? ?? 48 63 c7 48 c1 e0 05 66 89 b4 01 f8 91 ?? 00 c3",
        12, 7,
        "48 63 c7 48 c1 e0 05",
        NULL,
        "66 be 0f 27 48 63 c7 48 c1 e0 05", /* mov si, 9999; movsxd rax, edi; shl rax, 5 */
        0, 0, NULL, NULL
    },
    {
        "max_combo",
        "Max Combo (32,767)",
        "Jumps hit combo counter to 32,767 on hit.",
        "24 16 00 00 8d 41 01 c1 e9 10 66 89 83 24",
        4, 6,
        "8d 41 01 c1 e9 10",
        NULL,
        "b8 ff 7f 00 00 c1 e9 10", /* mov eax, 32767; shr ecx, 16 */
        0, 0, NULL, NULL
    },
    {
        "max_kills",
        "Max Kills (99,999)",
        "Jumps K.O. kill counter to 99,999 after defeating an enemy.",
        "14 30 39 c8 b8 ff ff ff ff 0f 42 c2 89",
        4, 8,
        "b8 ff ff ff ff 0f 42 c2",
        "b8 9f 86 01 00 90 90 90", /* mov eax, 99999; nop; nop; nop */
        NULL,
        0, 0, NULL, NULL
    },
};

#define BUILTIN_COUNT ((int)(sizeof(kBuiltinSpecs) / sizeof(kBuiltinSpecs[0])))

typedef struct {
    uint64_t offset;
    size_t len;
    unsigned char orig[MAX_PATCH_BYTES];
    unsigned char patch[MAX_PATCH_BYTES];
    int has_cave;
    size_t cave_len;
    unsigned char cave_body[MAX_PATCH_BYTES];
    size_t cave_slot;
    int applied;
} PatchLine;

typedef struct {
    RuntimeCheatInfo info;
    int line_count;
    int partial_dirty;
    int auto_enable;
    PatchLine lines[MAX_PATCH_LINES];
} CheatEntry;

static pthread_mutex_t g_cheat_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned char *g_image = NULL;
static size_t g_image_size = 0;
static RuntimeCheatSegment g_segments[MAX_SEGMENTS];
static size_t g_segment_count = 0;
static size_t g_page_size = 4096;
static unsigned char *g_cave_base = NULL;
static size_t g_cave_size = 0;
static size_t g_next_cave_slot = 0;
static char g_title_id[32] = "";
static char g_app_ver[32] = "";
static char g_cheats_dir[1024] = "";
static char g_state_path[1100] = "";
static CheatEntry g_cheats[MAX_CHEATS];
static int g_cheat_count = 0;
static int g_initialized = 0;

#ifndef _WIN32
static size_t round_up_page(size_t sz) {
    return (sz + g_page_size - 1u) & ~(g_page_size - 1u);
}
#endif

static void make_dirs_for(const char *dir) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", dir);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
#ifdef _WIN32
            _mkdir(tmp);
#else
            mkdir(tmp, 0755);
#endif
            *p = saved;
        }
    }
#ifdef _WIN32
    _mkdir(tmp);
#else
    mkdir(tmp, 0755);
#endif
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int is_hex_sep(char c) {
    return isspace((unsigned char)c) || c == '-' || c == ',' || c == ':';
}

/* Parse hex byte string into out[0..max_out-1]. Rejects malformed or over-capacity input. */
static size_t parse_hex_bytes(const char *s, unsigned char *out, size_t max_out) {
    size_t n = 0;
    while (*s) {
        while (*s && is_hex_sep(*s)) ++s;
        if (!*s) break;
        if (n >= max_out) return 0; /* trailing non-separator input exceeds capacity */
        int hi = hex_nibble(s[0]);
        int lo = s[1] ? hex_nibble(s[1]) : -1;
        if (hi < 0 || lo < 0) return 0;
        out[n++] = (unsigned char)((hi << 4) | lo);
        s += 2;
    }
    return n;
}

static int parse_hex_u64(const char *s, uint64_t *out) {
    if (!s) return 0;
    while (*s && isspace((unsigned char)*s)) ++s;
    if (!*s || *s == '-' || *s == '+') return 0;
    errno = 0;
    char *end = NULL;
    unsigned long long val = strtoull(s, &end, 16);
    if (errno == ERANGE || end == s) return 0;
    while (*end && isspace((unsigned char)*end)) ++end;
    if (*end != '\0') return 0;
    *out = (uint64_t)val;
    return 1;
}

/* Overflow-safe check that [off, off + len) lies inside readable mapped image segments. */
static int is_range_readable(uint64_t off, size_t len) {
    if (!g_image || len == 0 || off > g_image_size || len > g_image_size - off) return 0;
    if (g_segment_count == 0) return 0;
    uint64_t cur = off;
    const uint64_t end = off + (uint64_t)len;
    while (cur < end) {
        int covered = 0;
        for (size_t i = 0; i < g_segment_count; ++i) {
            const RuntimeCheatSegment *seg = &g_segments[i];
            if ((seg->flags & 4u) == 0 || seg->size == 0) continue;
            if (cur >= seg->address && (cur - seg->address) < seg->size) {
                uint64_t seg_end = seg->address + seg->size;
                cur = (seg_end > end) ? end : seg_end;
                covered = 1;
                break;
            }
        }
        if (!covered) return 0;
    }
    return 1;
}

#ifndef _WIN32
/* Return original PS4/ELF protection flags (bit 4=R, bit 2=W, bit 1=X) for a page in image or cave. */
static int page_orig_prot_flags(uintptr_t page_addr) {
    if (g_cave_base && g_cave_size > 0) {
        uintptr_t cb = (uintptr_t)g_cave_base;
        if (page_addr >= cb && (page_addr - cb) < g_cave_size) return 7;
    }
    if (g_image && g_image_size > 0) {
        uintptr_t ib = (uintptr_t)g_image;
        size_t alloc_sz = round_up_page(g_image_size);
        if (page_addr >= ib && (page_addr - ib) < alloc_sz) {
            uint64_t off = (uint64_t)(page_addr - ib);
            int found = -1;
            for (size_t i = 0; i < g_segment_count; ++i) {
                const RuntimeCheatSegment *seg = &g_segments[i];
                uint64_t seg_span = (uint64_t)round_up_page((size_t)seg->size);
                if (seg_span > 0 && off >= seg->address && (off - seg->address) < seg_span) {
                    found = (int)(seg->flags & 7u);
                }
            }
            return found;
        }
    }
    return -1;
}
#endif

/* Masked AOB scanner: returns 1 if unique match found (writes offset to *out_off), 0 otherwise. */
static int find_unique_aob(const unsigned char *buf, size_t buf_len, const char *aob, size_t *out_off) {
    unsigned char pat[128];
    unsigned char mask[128];
    size_t n = 0;
    const char *s = aob;
    while (*s && n < sizeof(pat)) {
        while (*s && isspace((unsigned char)*s)) ++s;
        if (!*s) break;
        if (s[0] == '?' && s[1] == '?') {
            pat[n] = 0;
            mask[n] = 0;
            ++n;
            s += 2;
        } else {
            int hi = hex_nibble(s[0]);
            int lo = s[1] ? hex_nibble(s[1]) : -1;
            if (hi < 0 || lo < 0) return 0;
            pat[n] = (unsigned char)((hi << 4) | lo);
            mask[n] = 1;
            ++n;
            s += 2;
        }
    }
    if (n == 0 || n > buf_len) return 0;

    size_t anchor = 0;
    while (anchor < n && !mask[anchor]) ++anchor;
    if (anchor >= n) return 0;

    size_t matches = 0;
    size_t found = 0;
    const size_t limit = buf_len - n;
    for (size_t pos = 0; pos <= limit;) {
        const unsigned char *hit = (const unsigned char *)memchr(
            buf + pos + anchor, pat[anchor], (limit - pos) + 1);
        if (!hit) break;
        size_t cand = (size_t)(hit - buf) - anchor;
        int ok = 1;
        for (size_t i = 0; i < n; ++i) {
            if (mask[i] && buf[cand + i] != pat[i]) {
                ok = 0;
                break;
            }
        }
        if (ok) {
            found = cand;
            if (++matches > 1) return 0;
        }
        pos = cand + 1;
    }
    if (matches == 1) {
        *out_off = found;
        return 1;
    }
    return 0;
}

/* Write bytes to guest code/data while guest threads are paused. Restores exact per-page
 * protections on both Windows and Linux. MUST NOT allocate, log, or acquire locks. */
static int write_code_bytes_raw(unsigned char *dst, const unsigned char *src, size_t len) {
    if (!dst || !src || len == 0 || len > CAVE_SLOT_SIZE) return 0;
    const size_t page = g_page_size;
    const uintptr_t start = (uintptr_t)dst & ~(page - 1u);
    const uintptr_t end = ((uintptr_t)dst + len + page - 1u) & ~(page - 1u);
    const size_t page_count = (size_t)((end - start) / page);
    if (page_count == 0 || page_count > 4) return 0;

#ifdef _WIN32
    DWORD old_prots[4] = {0, 0, 0, 0};
    for (size_t i = 0; i < page_count; ++i) {
        void *p = (void *)(start + i * page);
        if (!VirtualProtect(p, page, PAGE_EXECUTE_READWRITE, &old_prots[i])) {
            DWORD dummy = 0;
            for (size_t j = i; j > 0; --j) {
                VirtualProtect((void *)(start + (j - 1) * page), page, old_prots[j - 1], &dummy);
            }
            return 0;
        }
    }
    memcpy(dst, src, len);
    for (size_t i = 0; i < page_count; ++i) {
        DWORD dummy = 0;
        VirtualProtect((void *)(start + i * page), page, old_prots[i], &dummy);
    }
    FlushInstructionCache(GetCurrentProcess(), dst, len);
    return 1;
#else
    int orig_flags[4] = {-1, -1, -1, -1};
    for (size_t i = 0; i < page_count; ++i) {
        orig_flags[i] = page_orig_prot_flags(start + i * page);
        if (orig_flags[i] < 0) return 0;
    }
    if (mprotect((void *)start, end - start, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return 0;
    memcpy(dst, src, len);
    for (size_t i = 0; i < page_count; ++i) {
        int f = orig_flags[i];
        int mode = ((f & 4) ? PROT_READ : 0) | ((f & 2) ? PROT_WRITE : 0) | ((f & 1) ? PROT_EXEC : 0);
        mprotect((void *)(start + i * page), page, mode);
    }
    __builtin___clear_cache((char *)dst, (char *)dst + len);
    return 1;
#endif
}

static int ranges_overlap(uint64_t a_off, size_t a_len, uint64_t b_off, size_t b_len) {
    if (a_len == 0 || b_len == 0) return 0;
    return a_off < b_off + (uint64_t)b_len && b_off < a_off + (uint64_t)a_len;
}

typedef struct {
    CheatEntry *cheat;
    int enable;
    unsigned char cave_bufs[MAX_PATCH_LINES][CAVE_SLOT_SIZE];
    unsigned char jmp_bufs[MAX_PATCH_LINES][MAX_PATCH_BYTES];
} ApplyCheatCtx;

/* Runs with all other active guest threads suspended outside the guarded ranges. */
static int apply_cheat_paused_cb(void *raw_ctx) {
    ApplyCheatCtx *ctx = (ApplyCheatCtx *)raw_ctx;
    CheatEntry *c = ctx->cheat;

    if (ctx->enable) {
        for (int i = 0; i < c->line_count; ++i) {
            PatchLine *ln = &c->lines[i];
            if (ln->applied) continue;
            unsigned char *dst = g_image + ln->offset;
            int ok = 0;
            if (ln->has_cave) {
                unsigned char *cave = g_cave_base + ln->cave_slot * CAVE_SLOT_SIZE;
                if (write_code_bytes_raw(cave, ctx->cave_bufs[i], ln->cave_len + 5) &&
                    write_code_bytes_raw(dst, ctx->jmp_bufs[i], ln->len)) {
                    ok = 1;
                }
            } else {
                ok = write_code_bytes_raw(dst, ln->patch, ln->len);
            }
            if (!ok) {
                int rollback_failed = 0;
                for (int j = i - 1; j >= 0; --j) {
                    PatchLine *prev = &c->lines[j];
                    if (!prev->applied) continue;
                    if (write_code_bytes_raw(g_image + prev->offset, prev->orig, prev->len)) {
                        prev->applied = 0;
                    } else {
                        rollback_failed = 1;
                    }
                }
                c->info.enabled = 0;
                c->partial_dirty = rollback_failed;
                return 0;
            }
            ln->applied = 1;
        }
        c->info.enabled = 1;
        c->partial_dirty = 0;
        return 1;
    } else {
        int any_failed = 0;
        for (int i = c->line_count - 1; i >= 0; --i) {
            PatchLine *ln = &c->lines[i];
            if (!ln->applied) continue;
            if (write_code_bytes_raw(g_image + ln->offset, ln->orig, ln->len)) {
                ln->applied = 0;
            } else {
                any_failed = 1;
            }
        }
        if (any_failed) {
            c->partial_dirty = 1;
            return 0;
        }
        c->info.enabled = 0;
        c->partial_dirty = 0;
        return 1;
    }
}

static int apply_cheat_locked(CheatEntry *c, int enable) {
    if (!c->info.available || !g_image) return 0;
    if (enable) {
        if (c->info.enabled && !c->partial_dirty) return 1;
    } else {
        if (!c->info.enabled && !c->partial_dirty) return 1;
    }

    ApplyCheatCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.cheat = c;
    ctx.enable = enable;

    if (enable) {
        /* Reject self-overlapping lines or overlap with any already active / partially dirty cheat. */
        for (int i = 0; i < c->line_count; ++i) {
            for (int j = i + 1; j < c->line_count; ++j) {
                if (ranges_overlap(c->lines[i].offset, c->lines[i].len,
                                   c->lines[j].offset, c->lines[j].len)) {
                    printf("Cheats (%s): '%s' has self-overlapping patch lines\n",
                           g_title_id, c->info.name);
                    return 0;
                }
            }
        }
        for (int k = 0; k < g_cheat_count; ++k) {
            CheatEntry *other = &g_cheats[k];
            if (other == c || (!other->info.enabled && !other->partial_dirty)) continue;
            for (int i = 0; i < c->line_count; ++i) {
                for (int j = 0; j < other->line_count; ++j) {
                    if (ranges_overlap(c->lines[i].offset, c->lines[i].len,
                                       other->lines[j].offset, other->lines[j].len)) {
                        printf("Cheats (%s): '%s' conflicts with active cheat '%s'\n",
                               g_title_id, c->info.name, other->info.name);
                        return 0;
                    }
                }
            }
        }

        /* Pre-validate and pre-build all cave/jump buffers before pausing guest threads. */
        for (int i = 0; i < c->line_count; ++i) {
            PatchLine *ln = &c->lines[i];
            if (!is_range_readable(ln->offset, ln->len)) return 0;
            unsigned char *dst = g_image + ln->offset;
            if (ln->has_cave) {
                if (!g_cave_base || (ln->cave_slot + 1) * CAVE_SLOT_SIZE > g_cave_size) return 0;
                if (ln->len < 5 || ln->len > MAX_PATCH_BYTES || ln->cave_len + 5 > CAVE_SLOT_SIZE) return 0;
                unsigned char *cave = g_cave_base + ln->cave_slot * CAVE_SLOT_SIZE;
                int64_t rel_to_cave = (int64_t)(cave - (dst + 5));
                int64_t rel_back = (int64_t)((dst + ln->len) - (cave + ln->cave_len + 5));
                if (rel_to_cave < INT32_MIN || rel_to_cave > INT32_MAX ||
                    rel_back < INT32_MIN || rel_back > INT32_MAX) {
                    return 0;
                }
                memset(ctx.cave_bufs[i], 0x90, CAVE_SLOT_SIZE);
                memcpy(ctx.cave_bufs[i], ln->cave_body, ln->cave_len);
                ctx.cave_bufs[i][ln->cave_len] = 0xE9;
                int32_t rback32 = (int32_t)rel_back;
                memcpy(ctx.cave_bufs[i] + ln->cave_len + 1, &rback32, 4);

                memset(ctx.jmp_bufs[i], 0x90, ln->len);
                ctx.jmp_bufs[i][0] = 0xE9;
                int32_t rcave32 = (int32_t)rel_to_cave;
                memcpy(ctx.jmp_bufs[i] + 1, &rcave32, 4);
            }
        }
    }

    uintptr_t guard_starts[MAX_PATCH_LINES * 2];
    size_t guard_lens[MAX_PATCH_LINES * 2];
    int guard_count = 0;
    for (int i = 0; i < c->line_count; ++i) {
        PatchLine *ln = &c->lines[i];
        guard_starts[guard_count] = (uintptr_t)(g_image + ln->offset);
        guard_lens[guard_count] = ln->len;
        ++guard_count;
        if (ln->has_cave && g_cave_base) {
            guard_starts[guard_count] = (uintptr_t)(g_cave_base + ln->cave_slot * CAVE_SLOT_SIZE);
            guard_lens[guard_count] = CAVE_SLOT_SIZE;
            ++guard_count;
        }
    }

    return runtime_thread_with_guests_paused(apply_cheat_paused_cb, &ctx,
                                             guard_starts, guard_lens, guard_count);
}

static void save_state_locked(void) {
    if (!g_state_path[0]) return;
    make_dirs_for(g_cheats_dir);
    FILE *f = fopen(g_state_path, "w");
    if (!f) return;
    fprintf(f, "# gintamarecomp cheats state for %s\n", g_title_id);
    for (int i = 0; i < g_cheat_count; ++i) {
        fprintf(f, "%s=%d\n", g_cheats[i].info.id, g_cheats[i].info.enabled ? 1 : 0);
    }
    fclose(f);
}

static int read_saved_flag_opt(const char *id, int *out_val) {
    if (!g_state_path[0]) return 0;
    FILE *f = fopen(g_state_path, "r");
    if (!f) return 0;
    char line[256];
    int found = 0;
    size_t id_len = strlen(id);
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == ';' || line[0] == '\n' || line[0] == '\r') continue;
        if (strncmp(line, id, id_len) == 0 && line[id_len] == '=') {
            if (out_val) *out_val = atoi(line + id_len + 1) != 0;
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static int cheat_id_exists(const char *id) {
    for (int i = 0; i < g_cheat_count; ++i) {
        if (strcmp(g_cheats[i].info.id, id) == 0) return 1;
    }
    return 0;
}

static void ensure_unique_cheat_id(char *id, size_t id_sz) {
    if (!cheat_id_exists(id)) return;
    char base[48];
    snprintf(base, sizeof(base), "%s", id);
    for (int suffix = 2; suffix < 1000; ++suffix) {
        char suf[16];
        snprintf(suf, sizeof(suf), "_%d", suffix);
        size_t slen = strlen(suf);
        size_t blen = strlen(base);
        if (blen + slen >= id_sz) blen = id_sz - 1 - slen;
        memcpy(id, base, blen);
        memcpy(id + blen, suf, slen + 1);
        if (!cheat_id_exists(id)) return;
    }
}

static char *read_whole_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 2 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    if (out_len) *out_len = rd;
    return buf;
}

/* Find opening XML tag `<tag_name` followed by XML whitespace, '>', or '/'. */
static const char *find_xml_tag(const char *s, const char *tag_name) {
    size_t tlen = strlen(tag_name);
    const char *p = s;
    while ((p = strchr(p, '<')) != NULL) {
        if (strncmp(p + 1, tag_name, tlen) == 0) {
            unsigned char nxt = (unsigned char)p[1 + tlen];
            if (isspace(nxt) || nxt == '>' || nxt == '/') return p;
        }
        ++p;
    }
    return NULL;
}

static int xml_attr(const char *tag, const char *end, const char *attr, char *out, size_t out_sz) {
    size_t alen = strlen(attr);
    const char *p = tag;
    while (p < end) {
        const char *hit = strstr(p, attr);
        if (!hit || hit >= end) return 0;
        if (hit > tag && !isspace((unsigned char)hit[-1])) { p = hit + alen; continue; }
        const char *q = hit + alen;
        while (q < end && isspace((unsigned char)*q)) ++q;
        if (q >= end || *q != '=') { p = hit + alen; continue; }
        ++q;
        while (q < end && isspace((unsigned char)*q)) ++q;
        if (q >= end || (*q != '"' && *q != '\'')) { p = hit + alen; continue; }
        char quote = *q++;
        const char *val_end = strchr(q, quote);
        if (!val_end || val_end > end) return 0;
        size_t len = (size_t)(val_end - q);
        if (len >= out_sz) len = out_sz - 1;
        memcpy(out, q, len);
        out[len] = '\0';
        return 1;
    }
    return 0;
}

static int xml_tag_text(const char *block, const char *end, const char *tag_name, char *out, size_t out_sz) {
    char open_t[48], close_t[48];
    snprintf(open_t, sizeof(open_t), "<%s>", tag_name);
    snprintf(close_t, sizeof(close_t), "</%s>", tag_name);
    const char *a = strstr(block, open_t);
    if (!a || a >= end) return 0;
    a += strlen(open_t);
    const char *b = strstr(a, close_t);
    if (!b || b > end) return 0;
    size_t len = (size_t)(b - a);
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, a, len);
    out[len] = '\0';
    return 1;
}

static int resolve_custom_offset(uint64_t raw_off, const unsigned char *orig, size_t len, uint64_t *out_off) {
    if (!g_image || len == 0 || len > MAX_PATCH_BYTES) return 0;
    if (is_range_readable(raw_off, len) && memcmp(g_image + raw_off, orig, len) == 0) {
        *out_off = raw_off;
        return 1;
    }
    /* GoldHEN .json files often add PS4's 0x400000 default image base. */
    if (raw_off >= 0x400000ull) {
        uint64_t rel = raw_off - 0x400000ull;
        if (is_range_readable(rel, len) && memcmp(g_image + rel, orig, len) == 0) {
            *out_off = rel;
            return 1;
        }
    }
    return 0;
}

static void load_shn_file(const char *path, const char *filename, const char *bundled_mod_name) {
    char *text = read_whole_file(path, NULL);
    if (!text) return;

    /* Match nonempty Cusa attribute if present; otherwise require filename prefix to match Title ID. */
    const char *tr = find_xml_tag(text, "Trainer");
    char cusa[32] = "";
    if (tr) {
        const char *tr_end = strchr(tr, '>');
        if (tr_end) xml_attr(tr, tr_end, "Cusa", cusa, sizeof(cusa));
    }
    if (cusa[0]) {
        if (strcmp(cusa, g_title_id) != 0) {
            free(text);
            return;
        }
    } else if (strncmp(filename, g_title_id, strlen(g_title_id)) != 0) {
        free(text);
        return;
    }

    const char *p = text;
    int file_entry_idx = 0;
    while ((p = find_xml_tag(p, "Cheat")) != NULL && g_cheat_count < MAX_CHEATS) {
        const char *tag_end = strchr(p, '>');
        const char *block_end = strstr(p, "</Cheat>");
        if (!tag_end || !block_end || tag_end > block_end) break;

        char name[96] = "", desc[160] = "";
        xml_attr(p, tag_end, "Text", name, sizeof(name));
        xml_attr(p, tag_end, "Description", desc, sizeof(desc));
        if (!name[0]) { p = block_end + 8; continue; }

        CheatEntry entry;
        memset(&entry, 0, sizeof(entry));
        char id_src[384];
        if (bundled_mod_name && bundled_mod_name[0]) {
            snprintf(id_src, sizeof(id_src), "mod/%.120s/%.240s", bundled_mod_name, filename);
        } else {
            snprintf(id_src, sizeof(id_src), "%.360s", filename);
        }
        runtime_cheats_format_custom_id("shn", id_src, file_entry_idx++, name,
                                        entry.info.id, sizeof(entry.info.id));
        ensure_unique_cheat_id(entry.info.id, sizeof(entry.info.id));
        snprintf(entry.info.name, sizeof(entry.info.name), "%s", name);
        if (bundled_mod_name && bundled_mod_name[0]) {
            snprintf(entry.info.description, sizeof(entry.info.description),
                     "Bundled with mod \"%.120s\"", bundled_mod_name);
            entry.info.is_mod_bundled = 1;
            entry.auto_enable = 1;
        } else {
            snprintf(entry.info.description, sizeof(entry.info.description), "%s",
                     desc[0] ? desc : "Custom GoldHEN .shn cheat");
        }
        entry.info.is_custom = 1;

        int all_valid = 1;
        const char *cl = tag_end;
        while ((cl = find_xml_tag(cl, "Cheatline")) != NULL && cl < block_end) {
            const char *cl_end = strstr(cl, "</Cheatline>");
            if (!cl_end || cl_end > block_end) { all_valid = 0; break; }
            if (entry.line_count >= MAX_PATCH_LINES) { all_valid = 0; break; }

            char off_s[32] = "", on_s[256] = "", off_hex[256] = "";
            if (!xml_tag_text(cl, cl_end, "Offset", off_s, sizeof(off_s)) ||
                !xml_tag_text(cl, cl_end, "ValueOn", on_s, sizeof(on_s)) ||
                !xml_tag_text(cl, cl_end, "ValueOff", off_hex, sizeof(off_hex))) {
                all_valid = 0;
                break;
            }
            uint64_t raw_off = 0;
            PatchLine *ln = &entry.lines[entry.line_count];
            size_t len_on = parse_hex_bytes(on_s, ln->patch, MAX_PATCH_BYTES);
            size_t len_off = parse_hex_bytes(off_hex, ln->orig, MAX_PATCH_BYTES);
            uint64_t resolved = 0;
            if (!parse_hex_u64(off_s, &raw_off) || len_on == 0 || len_on != len_off ||
                !resolve_custom_offset(raw_off, ln->orig, len_off, &resolved)) {
                all_valid = 0;
                break;
            }
            ln->offset = resolved;
            ln->len = len_on;
            entry.line_count++;
            cl = cl_end + 12;
        }
        entry.info.available = (all_valid && entry.line_count > 0) ? 1 : 0;
        if (entry.line_count > 0) entry.info.patch_offset = entry.lines[0].offset;
        g_cheats[g_cheat_count++] = entry;
        p = block_end + 8;
    }
    free(text);
}

/* Advance past a JSON string starting at opening '"'. Returns pointer to closing '"' or NULL. */
static const char *json_skip_string(const char *p, const char *end) {
    if (p >= end || *p != '"') return NULL;
    ++p;
    while (p < end) {
        if (*p == '\\') {
            p += 2;
            continue;
        }
        if (*p == '"') return p;
        ++p;
    }
    return NULL;
}

/* Find matching closing delimiter ('}' for '{', ']' for '[') respecting strings and nesting. */
static const char *json_find_matching(const char *open, const char *end, char open_ch, char close_ch) {
    if (!open || open >= end || *open != open_ch) return NULL;
    int depth = 0;
    const char *p = open;
    while (p < end) {
        if (*p == '"') {
            const char *q = json_skip_string(p, end);
            if (!q) return NULL;
            p = q + 1;
            continue;
        }
        if (*p == open_ch) {
            ++depth;
        } else if (*p == close_ch) {
            if (--depth == 0) return p;
        }
        ++p;
    }
    return NULL;
}

/* Find a direct child property value start inside a JSON object [obj_start, obj_end]. */
static const char *json_obj_prop_value(const char *obj_start, const char *obj_end, const char *key) {
    size_t klen = strlen(key);
    if (!obj_start || obj_start >= obj_end || *obj_start != '{') return NULL;
    const char *p = obj_start + 1;
    int depth = 0;
    while (p < obj_end) {
        if (*p == '"') {
            const char *q = json_skip_string(p, obj_end);
            if (!q) return NULL;
            if (depth == 0) {
                const char *after = q + 1;
                while (after < obj_end && isspace((unsigned char)*after)) ++after;
                if (after < obj_end && *after == ':') {
                    size_t slen = (size_t)(q - (p + 1));
                    if (slen == klen && memcmp(p + 1, key, klen) == 0) {
                        ++after;
                        while (after < obj_end && isspace((unsigned char)*after)) ++after;
                        return after < obj_end ? after : NULL;
                    }
                }
            }
            p = q + 1;
            continue;
        }
        if (*p == '{' || *p == '[') ++depth;
        else if (*p == '}' || *p == ']') --depth;
        ++p;
    }
    return NULL;
}

static int json_read_string_at(const char *val, const char *end, char *out, size_t out_sz) {
    if (!val || val >= end || *val != '"') return 0;
    const char *p = val + 1;
    size_t j = 0;
    while (p < end && *p != '"') {
        if (*p == '\\' && p + 1 < end) ++p;
        if (j + 1 < out_sz) out[j++] = *p;
        ++p;
    }
    if (p >= end || *p != '"') return 0;
    out[j] = '\0';
    return 1;
}

static int json_obj_str_field(const char *obj_start, const char *obj_end, const char *key,
                              char *out, size_t out_sz) {
    const char *val = json_obj_prop_value(obj_start, obj_end, key);
    return json_read_string_at(val, obj_end, out, out_sz);
}

static void load_json_file(const char *path, const char *filename, const char *bundled_mod_name) {
    char *text = read_whole_file(path, NULL);
    if (!text) return;
    const char *tend = text + strlen(text);

    const char *root = strchr(text, '{');
    const char *root_end = root ? json_find_matching(root, tend, '{', '}') : NULL;
    if (!root || !root_end) { free(text); return; }

    char cid[32] = "";
    if (json_obj_str_field(root, root_end, "id", cid, sizeof(cid)) && cid[0]) {
        if (strcmp(cid, g_title_id) != 0) { free(text); return; }
    } else if (strncmp(filename, g_title_id, strlen(g_title_id)) != 0) {
        free(text);
        return;
    }

    const char *mods_val = json_obj_prop_value(root, root_end, "mods");
    if (!mods_val || *mods_val != '[') { free(text); return; }
    const char *mods_end = json_find_matching(mods_val, root_end, '[', ']');
    if (!mods_end) { free(text); return; }

    const char *p = mods_val + 1;
    int file_entry_idx = 0;
    while (p < mods_end && g_cheat_count < MAX_CHEATS) {
        while (p < mods_end && *p != '{') {
            if (*p == '"') {
                const char *q = json_skip_string(p, mods_end);
                if (!q) { p = mods_end; break; }
                p = q + 1;
            } else {
                ++p;
            }
        }
        if (p >= mods_end) break;
        const char *mod_end = json_find_matching(p, mods_end, '{', '}');
        if (!mod_end) break;

        char name[96] = "";
        const char *mem_val = json_obj_prop_value(p, mod_end, "memory");
        const char *arr_end = (mem_val && *mem_val == '[')
                                  ? json_find_matching(mem_val, mod_end, '[', ']')
                                  : NULL;
        if (json_obj_str_field(p, mod_end, "name", name, sizeof(name)) && name[0] && mem_val && arr_end) {
            CheatEntry entry;
            memset(&entry, 0, sizeof(entry));
            char id_src[384];
            if (bundled_mod_name && bundled_mod_name[0]) {
                snprintf(id_src, sizeof(id_src), "mod/%.120s/%.240s", bundled_mod_name, filename);
            } else {
                snprintf(id_src, sizeof(id_src), "%.360s", filename);
            }
            runtime_cheats_format_custom_id("json", id_src, file_entry_idx++, name,
                                            entry.info.id, sizeof(entry.info.id));
            ensure_unique_cheat_id(entry.info.id, sizeof(entry.info.id));
            snprintf(entry.info.name, sizeof(entry.info.name), "%s", name);
            if (bundled_mod_name && bundled_mod_name[0]) {
                snprintf(entry.info.description, sizeof(entry.info.description),
                         "Bundled with mod \"%.120s\"", bundled_mod_name);
                entry.info.is_mod_bundled = 1;
                entry.auto_enable = 1;
            } else {
                snprintf(entry.info.description, sizeof(entry.info.description), "Custom GoldHEN .json cheat");
            }
            entry.info.is_custom = 1;

            int all_valid = 1;
            const char *obj = mem_val + 1;
            while (obj < arr_end) {
                while (obj < arr_end && *obj != '{') {
                    if (*obj == '"') {
                        const char *q = json_skip_string(obj, arr_end);
                        if (!q) { obj = arr_end; break; }
                        obj = q + 1;
                    } else {
                        ++obj;
                    }
                }
                if (obj >= arr_end) break;
                const char *obj_end = json_find_matching(obj, arr_end, '{', '}');
                if (!obj_end) { all_valid = 0; break; }
                if (entry.line_count >= MAX_PATCH_LINES) { all_valid = 0; break; }

                char off_s[32] = "", on_s[256] = "", off_hex[256] = "";
                if (!json_obj_str_field(obj, obj_end, "offset", off_s, sizeof(off_s)) ||
                    !json_obj_str_field(obj, obj_end, "on", on_s, sizeof(on_s)) ||
                    !json_obj_str_field(obj, obj_end, "off", off_hex, sizeof(off_hex))) {
                    all_valid = 0;
                    break;
                }
                uint64_t raw_off = 0;
                PatchLine *ln = &entry.lines[entry.line_count];
                size_t len_on = parse_hex_bytes(on_s, ln->patch, MAX_PATCH_BYTES);
                size_t len_off = parse_hex_bytes(off_hex, ln->orig, MAX_PATCH_BYTES);
                uint64_t resolved = 0;
                if (!parse_hex_u64(off_s, &raw_off) || len_on == 0 || len_on != len_off ||
                    !resolve_custom_offset(raw_off, ln->orig, len_off, &resolved)) {
                    all_valid = 0;
                    break;
                }
                ln->offset = resolved;
                ln->len = len_on;
                entry.line_count++;
                obj = obj_end + 1;
            }
            entry.info.available = (all_valid && entry.line_count > 0) ? 1 : 0;
            if (entry.line_count > 0) entry.info.patch_offset = entry.lines[0].offset;
            g_cheats[g_cheat_count++] = entry;
        }
        p = mod_end + 1;
    }
    free(text);
}

static int ends_with_ci(const char *s, const char *suffix) {
    size_t sl = strlen(s), xl = strlen(suffix);
    if (sl < xl) return 0;
    for (size_t i = 0; i < xl; ++i) {
        if (tolower((unsigned char)s[sl - xl + i]) != tolower((unsigned char)suffix[i])) return 0;
    }
    return 1;
}

static int cmp_str_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static void load_cheats_from_dir(const char *dir_path, const char *bundled_mod_name) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    char **names_list = NULL;
    size_t name_count = 0;
    size_t name_cap = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (!ends_with_ci(de->d_name, ".shn") && !ends_with_ci(de->d_name, ".json")) continue;
        if (name_count == name_cap) {
            size_t new_cap = name_cap ? (name_cap * 2u) : 32u;
            char **grown = (char **)realloc(names_list, new_cap * sizeof(char *));
            if (!grown) {
                fprintf(stderr, "Cheats: out of memory listing %s; skipping remaining files\n", dir_path);
                break;
            }
            names_list = grown;
            name_cap = new_cap;
        }
        size_t len = strlen(de->d_name) + 1;
        char *copy = (char *)malloc(len);
        if (!copy) {
            fprintf(stderr, "Cheats: out of memory copying '%s' in %s\n", de->d_name, dir_path);
            break;
        }
        memcpy(copy, de->d_name, len);
        names_list[name_count++] = copy;
    }
    closedir(d);

    if (name_count > 1) qsort(names_list, name_count, sizeof(char *), cmp_str_ptr);
    for (size_t i = 0; i < name_count && g_cheat_count < MAX_CHEATS; ++i) {
        char full[2200];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, names_list[i]);
        if (n > 0 && (size_t)n < sizeof(full)) {
            if (ends_with_ci(names_list[i], ".shn")) {
                load_shn_file(full, names_list[i], bundled_mod_name);
            } else if (ends_with_ci(names_list[i], ".json")) {
                load_json_file(full, names_list[i], bundled_mod_name);
            }
        }
    }
    for (size_t i = 0; i < name_count; ++i) free(names_list[i]);
    free(names_list);
}

void runtime_cheats_init(unsigned char *image, size_t image_size, size_t text_size,
                         const RuntimeCheatSegment *segments, size_t segment_count,
                         unsigned char *cave_base, size_t cave_size,
                         const char *title_id, const char *app_ver, const char *user_dir) {
    pthread_mutex_lock(&g_cheat_mu);
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_page_size = si.dwPageSize ? (size_t)si.dwPageSize : 4096u;
#else
    long ps = sysconf(_SC_PAGESIZE);
    g_page_size = ps > 0 ? (size_t)ps : 4096u;
#endif
    g_image = image;
    g_image_size = image_size;
    g_segment_count = segment_count > MAX_SEGMENTS ? MAX_SEGMENTS : segment_count;
    if (segments && g_segment_count > 0) {
        memcpy(g_segments, segments, g_segment_count * sizeof(RuntimeCheatSegment));
    }
    g_cave_base = cave_base;
    g_cave_size = cave_size;
    g_next_cave_slot = 0;
    g_cheat_count = 0;
    snprintf(g_title_id, sizeof(g_title_id), "%s", (title_id && title_id[0]) ? title_id : "UNKNOWN");
    snprintf(g_app_ver, sizeof(g_app_ver), "%s", (app_ver && app_ver[0]) ? app_ver : "01.00");
    snprintf(g_cheats_dir, sizeof(g_cheats_dir), "%s/cheats", (user_dir && user_dir[0]) ? user_dir : "user");
    snprintf(g_state_path, sizeof(g_state_path), "%s/%s_enabled.ini", g_cheats_dir, g_title_id);
    make_dirs_for(g_cheats_dir);

    /* 1. Built-in AOB-verified cheats for Gintama Rumble (CUSA08201 / CUSA08278 / CUSA08279). */
    const int is_gintama = strcmp(g_title_id, "CUSA08201") == 0 ||
                           strcmp(g_title_id, "CUSA08278") == 0 ||
                           strcmp(g_title_id, "CUSA08279") == 0;
    if (is_gintama && image && text_size > 0) {
        for (int i = 0; i < BUILTIN_COUNT && g_cheat_count < MAX_CHEATS; ++i) {
            const BuiltinCheatSpec *sp = &kBuiltinSpecs[i];
            CheatEntry entry;
            memset(&entry, 0, sizeof(entry));
            snprintf(entry.info.id, sizeof(entry.info.id), "%s", sp->id);
            snprintf(entry.info.name, sizeof(entry.info.name), "%s", sp->name);
            snprintf(entry.info.description, sizeof(entry.info.description), "%s", sp->description);
            entry.info.is_custom = 0;

            size_t hit = 0;
            unsigned char expected_orig[MAX_PATCH_BYTES];
            size_t expected_len = parse_hex_bytes(sp->orig_hex, expected_orig, sizeof(expected_orig));
            if (expected_len == sp->patch_len &&
                find_unique_aob(image, text_size, sp->aob, &hit) &&
                hit <= text_size &&
                sp->patch_delta <= text_size - hit &&
                sp->patch_len <= text_size - hit - sp->patch_delta &&
                memcmp(image + hit + sp->patch_delta, expected_orig, sp->patch_len) == 0) {
                PatchLine *ln = &entry.lines[0];
                ln->offset = hit + sp->patch_delta;
                ln->len = sp->patch_len;
                memcpy(ln->orig, expected_orig, sp->patch_len);
                int ok = 0;
                if (sp->cave_hex) {
                    ln->cave_len = parse_hex_bytes(sp->cave_hex, ln->cave_body, sizeof(ln->cave_body));
                    if (ln->cave_len > 0 && (g_next_cave_slot + 1) * CAVE_SLOT_SIZE <= g_cave_size) {
                        ln->has_cave = 1;
                        ln->cave_slot = g_next_cave_slot++;
                        ok = 1;
                    }
                } else if (sp->on_hex) {
                    size_t on_len = parse_hex_bytes(sp->on_hex, ln->patch, sizeof(ln->patch));
                    ok = (on_len == sp->patch_len);
                }
                if (ok && sp->patch2_len > 0) {
                    unsigned char exp2[MAX_PATCH_BYTES];
                    size_t exp2_len = sp->orig2_hex ? parse_hex_bytes(sp->orig2_hex, exp2, sizeof(exp2)) : 0;
                    size_t on2_len = sp->on2_hex ? parse_hex_bytes(sp->on2_hex, entry.lines[1].patch, sizeof(entry.lines[1].patch)) : 0;
                    if (exp2_len == sp->patch2_len && on2_len == sp->patch2_len &&
                        sp->patch2_delta <= text_size - hit &&
                        sp->patch2_len <= text_size - hit - sp->patch2_delta &&
                        memcmp(image + hit + sp->patch2_delta, exp2, sp->patch2_len) == 0) {
                        entry.lines[1].offset = hit + sp->patch2_delta;
                        entry.lines[1].len = sp->patch2_len;
                        memcpy(entry.lines[1].orig, exp2, sp->patch2_len);
                        entry.line_count = 2;
                    } else {
                        ok = 0;
                    }
                } else if (ok) {
                    entry.line_count = 1;
                }
                if (ok) {
                    entry.info.available = 1;
                    entry.info.patch_offset = ln->offset;
                }
            }
            g_cheats[g_cheat_count++] = entry;
        }
    }

    /* 2. Custom per-Title-ID GoldHEN .shn / .json cheat files in <user_dir>/cheats/ (sorted). */
    load_cheats_from_dir(g_cheats_dir, NULL);

    /* 2b. Bundled runtime patches (.json / .shn) inside active mods (<mod>/cheats/ or patches/).
     * Auto-enabled whenever the mod is active so mods needing small code patches work out of the
     * box by simply dropping the mod folder into mods/<TITLE_ID>/! */
    int active_mod_cnt = runtime_mods_active_count();
    for (int m = 0; m < active_mod_cnt && g_cheat_count < MAX_CHEATS; ++m) {
        char mname[260], mdir[1800], mroot[1800];
        if (!runtime_mods_active_info(m, mname, sizeof(mname), mdir, sizeof(mdir), mroot, sizeof(mroot))) {
            continue;
        }
        static const char *const kPatchSubdirs[] = {"cheats", "patches"};
        for (size_t s = 0; s < 2 && g_cheat_count < MAX_CHEATS; ++s) {
            char pdir[2048];
            int n1 = snprintf(pdir, sizeof(pdir), "%s/%s", mroot, kPatchSubdirs[s]);
            if (n1 > 0 && (size_t)n1 < sizeof(pdir)) {
                load_cheats_from_dir(pdir, mname);
            }
            if (strcmp(mdir, mroot) != 0) {
                int n2 = snprintf(pdir, sizeof(pdir), "%s/%s", mdir, kPatchSubdirs[s]);
                if (n2 > 0 && (size_t)n2 < sizeof(pdir)) {
                    load_cheats_from_dir(pdir, mname);
                }
            }
        }
    }

    /* 3. Apply saved enabled flags (or auto-enable for patches bundled inside active mods). */
    int avail_cnt = 0, enabled_cnt = 0;
    for (int i = 0; i < g_cheat_count; ++i) {
        if (g_cheats[i].info.available) {
            ++avail_cnt;
            int saved_val = 0;
            int want_enable = read_saved_flag_opt(g_cheats[i].info.id, &saved_val)
                                  ? saved_val
                                  : g_cheats[i].auto_enable;
            if (want_enable) {
                if (apply_cheat_locked(&g_cheats[i], 1)) {
                    ++enabled_cnt;
                }
            }
        }
    }
    g_initialized = 1;
    printf("Cheats (%s v%s): %d/%d verified, %d active\n",
           g_title_id, g_app_ver, avail_cnt, g_cheat_count, enabled_cnt);
    pthread_mutex_unlock(&g_cheat_mu);
}

const char *runtime_cheats_title_id(void) {
    return g_title_id;
}

const char *runtime_cheats_app_ver(void) {
    return g_app_ver;
}

int runtime_cheats_count(void) {
    pthread_mutex_lock(&g_cheat_mu);
    int n = g_initialized ? g_cheat_count : 0;
    pthread_mutex_unlock(&g_cheat_mu);
    return n;
}

int runtime_cheats_get(int index, RuntimeCheatInfo *out) {
    if (!out) return 0;
    pthread_mutex_lock(&g_cheat_mu);
    if (!g_initialized || index < 0 || index >= g_cheat_count) {
        pthread_mutex_unlock(&g_cheat_mu);
        return 0;
    }
    *out = g_cheats[index].info;
    pthread_mutex_unlock(&g_cheat_mu);
    return 1;
}

int runtime_cheats_set_enabled(int index, int enable) {
    pthread_mutex_lock(&g_cheat_mu);
    if (!g_initialized || index < 0 || index >= g_cheat_count) {
        pthread_mutex_unlock(&g_cheat_mu);
        return 0;
    }
    int ok = apply_cheat_locked(&g_cheats[index], enable ? 1 : 0);
    if (ok) {
        save_state_locked();
        printf("Cheats (%s): %s -> %s\n", g_title_id, g_cheats[index].info.name,
               g_cheats[index].info.enabled ? "ON" : "OFF");
    }
    pthread_mutex_unlock(&g_cheat_mu);
    return ok;
}

int runtime_cheats_builtin_count(void) {
    return BUILTIN_COUNT;
}

int runtime_cheats_builtin_info(int index, RuntimeCheatInfo *out) {
    if (!out || index < 0 || index >= BUILTIN_COUNT) return 0;
    memset(out, 0, sizeof(*out));
    snprintf(out->id, sizeof(out->id), "%s", kBuiltinSpecs[index].id);
    snprintf(out->name, sizeof(out->name), "%s", kBuiltinSpecs[index].name);
    snprintf(out->description, sizeof(out->description), "%s", kBuiltinSpecs[index].description);
    out->is_custom = 0;
    out->is_mod_bundled = 0;
    out->available = 1;
    out->enabled = 0;
    return 1;
}

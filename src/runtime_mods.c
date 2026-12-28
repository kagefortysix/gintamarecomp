// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
/* Per-Title-ID loose-file virtual mod overlay for Gintama Rumble (CUSA08201 / CUSA08278 / CUSA08279).
 * Scans <user_dir>/mods/<TITLE_ID>/ in priority order from mods.ini (top = highest priority),
 * indexes all regular asset files into a case-insensitive O(1) hash table, and intercepts
 * /app0/ and /hostapp/ lookups in runtime_file.c without modifying or symlinking the game dump. */
#define _GNU_SOURCE
#include "runtime_mods.h"
#include "runtime.h"
#include "../gpu/shim/bb_env.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <direct.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#define MAX_MODS 128
#define MOD_NAME_MAX 260 /* Covers full 255-byte NTFS/POSIX filename component + NUL */
#define MAX_WALK_DEPTH 16

typedef struct {
    char *rel_lower; /* normalized lowercase relative path (forward slashes, no leading slash) */
    char *host_path; /* host filesystem path to the mod file */
    int mod_idx;     /* index into g_mod_names[] */
} ModFileSlot;

static pthread_rwlock_t g_mods_rwlock = PTHREAD_RWLOCK_INITIALIZER;
static ModFileSlot *g_table = NULL;
static size_t g_table_cap = 0;
static size_t g_table_count = 0;
static char g_mod_names[MAX_MODS][MOD_NAME_MAX];
static char g_mod_dirs[MAX_MODS][1800];
static char g_mod_roots[MAX_MODS][1800];
static int g_active_mods = 0;
static size_t g_conflicts = 0;
static int g_mod_trace = 0;
static unsigned g_trace_logged = 0;

static const char *const kAssetFolders[] = {
    "binary", "effect", "fnames", "leveldata", "model", "motion", "movie",
    "placement", "posteffectvolume", "saveicon", "sound", "system", "text",
    "ui", "ui_eng", "ui_han", "ui_cht", "ui_kor", "dvdroot_ps4",
};

static int is_asset_folder(const char *name) {
    for (size_t i = 0; i < sizeof(kAssetFolders) / sizeof(kAssetFolders[0]); ++i) {
        if (strcasecmp(name, kAssetFolders[i]) == 0) return 1;
    }
    return 0;
}

static int is_metadata_filename(const char *name) {
    if (strcasecmp(name, "mod.ini") == 0) return 1;
    if (strncasecmp(name, "readme", 6) == 0) return 1;
    const char *dot = strrchr(name, '.');
    if (dot && (strcasecmp(dot, ".txt") == 0 || strcasecmp(dot, ".md") == 0 ||
                strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0 ||
                strcasecmp(dot, ".png") == 0 || strcasecmp(dot, ".bat") == 0 ||
                strcasecmp(dot, ".sh") == 0 || strcasecmp(dot, ".py") == 0)) {
        return 1;
    }
    return 0;
}

/* Never let mods replace PS4 executables, PRX modules, or system metadata (param.sfo, trophy). */
static int is_blocked_rel_path(const char *rel_lower) {
    if (!rel_lower || !rel_lower[0]) return 1;
    if (strcmp(rel_lower, "eboot.bin") == 0 || strcmp(rel_lower, "mod.ini") == 0) return 1;
    if (strncmp(rel_lower, "sce_module/", 11) == 0 || strcmp(rel_lower, "sce_module") == 0) return 1;
    if (strncmp(rel_lower, "sce_sys/", 8) == 0 || strcmp(rel_lower, "sce_sys") == 0) return 1;
    if (strncmp(rel_lower, "cheats/", 7) == 0 || strcmp(rel_lower, "cheats") == 0) return 1;
    if (strncmp(rel_lower, "patches/", 8) == 0 || strcmp(rel_lower, "patches") == 0) return 1;
    /* Ignore top-level metadata/installer files when placed at mod root. */
    if (!strchr(rel_lower, '/') && is_metadata_filename(rel_lower)) return 1;
    return 0;
}

/* Folder names must be non-hidden, non-comment-prefixed, single-line, and fit without truncation. */
static int is_safe_folder_name(const char *name) {
    if (!name || !name[0] || name[0] == '.' || name[0] == '#' || name[0] == ';') return 0;
    size_t len = 0;
    for (const char *p = name; *p; ++p, ++len) {
        if (*p == '/' || *p == '\\' || *p == '\r' || *p == '\n') return 0;
    }
    if (len == 0 || len >= MOD_NAME_MAX) return 0;
    return 1;
}

static int is_symlink_path(const char *path) {
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
#else
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
#endif
}

static int is_dir_path(const char *path) {
    if (is_symlink_path(path)) return 0;
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int is_reg_file_path(const char *path) {
    if (is_symlink_path(path)) return 0;
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static uint64_t fnv1a_lower(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        unsigned char c = (*p == '\\') ? '/' : (unsigned char)tolower(*p);
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

static void table_clear_locked(void) {
    if (g_table) {
        for (size_t i = 0; i < g_table_cap; ++i) {
            free(g_table[i].rel_lower);
            free(g_table[i].host_path);
        }
        free(g_table);
    }
    g_table = NULL;
    g_table_cap = 0;
    g_table_count = 0;
    g_active_mods = 0;
    g_conflicts = 0;
    g_trace_logged = 0;
}

static int table_grow_locked(size_t new_cap) {
    ModFileSlot *nt = (ModFileSlot *)calloc(new_cap, sizeof(ModFileSlot));
    if (!nt) return 0;
    for (size_t i = 0; i < g_table_cap; ++i) {
        if (!g_table[i].rel_lower) continue;
        size_t idx = (size_t)(fnv1a_lower(g_table[i].rel_lower) & (new_cap - 1u));
        while (nt[idx].rel_lower) idx = (idx + 1u) & (new_cap - 1u);
        nt[idx] = g_table[i];
    }
    free(g_table);
    g_table = nt;
    g_table_cap = new_cap;
    return 1;
}

/* First-wins insert (mods are scanned from highest priority to lowest). */
static void table_insert_locked(const char *rel_lower, const char *host_path, int mod_idx) {
    if (g_table_cap == 0) {
        if (!table_grow_locked(256)) return;
    } else if ((g_table_count + 1u) * 10u >= g_table_cap * 7u) {
        if (!table_grow_locked(g_table_cap * 2u)) return;
    }
    size_t idx = (size_t)(fnv1a_lower(rel_lower) & (g_table_cap - 1u));
    while (g_table[idx].rel_lower) {
        if (strcmp(g_table[idx].rel_lower, rel_lower) == 0) {
            ++g_conflicts;
            return; /* Higher-priority mod already owns this path. */
        }
        idx = (idx + 1u) & (g_table_cap - 1u);
    }
    char *rk = strdup(rel_lower);
    char *hp = strdup(host_path);
    if (!rk || !hp) {
        free(rk);
        free(hp);
        return;
    }
    g_table[idx].rel_lower = rk;
    g_table[idx].host_path = hp;
    g_table[idx].mod_idx = mod_idx;
    ++g_table_count;
}

/* Check if dir directly contains any recognized Gintama Rumble top-level asset folder. */
static int has_recognized_asset_subdir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int found = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        if (!is_asset_folder(e->d_name)) continue;
        char sub[1800];
        int n = snprintf(sub, sizeof(sub), "%s/%s", dir, e->d_name);
        if (n > 0 && (size_t)n < sizeof(sub) && is_dir_path(sub)) {
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}

/* Resolve the effective /app0/ root inside a mod folder (supports direct layout, app0/,
 * <TITLE_ID>/, or a single extracted wrapper folder). */
static void find_mod_content_root(const char *mod_dir, const char *title_id, int depth,
                                  char *out, size_t out_sz) {
    snprintf(out, out_sz, "%s", mod_dir);
    if (depth > 2) return;
    if (has_recognized_asset_subdir(mod_dir)) return;

    /* Check <mod_dir>/app0 or <mod_dir>/<TITLE_ID> */
    const char *wrappers[2] = {"app0", title_id};
    for (int i = 0; i < 2; ++i) {
        if (!wrappers[i] || !wrappers[i][0]) continue;
        DIR *d = opendir(mod_dir);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            if (strcasecmp(e->d_name, wrappers[i]) == 0) {
                char sub[1800];
                int n = snprintf(sub, sizeof(sub), "%s/%s", mod_dir, e->d_name);
                if (n > 0 && (size_t)n < sizeof(sub) && is_dir_path(sub)) {
                    closedir(d);
                    find_mod_content_root(sub, title_id, depth + 1, out, out_sz);
                    return;
                }
            }
        }
        closedir(d);
    }

    /* Check single wrapper subdirectory (e.g. extracted zip folder) with no non-metadata files */
    DIR *d = opendir(mod_dir);
    if (!d) return;
    char only_sub[1800] = "";
    int sub_count = 0;
    int non_meta_files = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char full[1800];
        int n = snprintf(full, sizeof(full), "%s/%s", mod_dir, e->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        if (is_dir_path(full)) {
            ++sub_count;
            if (sub_count == 1) snprintf(only_sub, sizeof(only_sub), "%s", full);
        } else if (is_reg_file_path(full)) {
            if (!is_metadata_filename(e->d_name)) ++non_meta_files;
        }
    }
    closedir(d);
    if (sub_count == 1 && non_meta_files == 0 && only_sub[0]) {
        char cand[1800];
        find_mod_content_root(only_sub, title_id, depth + 1, cand, sizeof(cand));
        if (has_recognized_asset_subdir(cand)) {
            snprintf(out, out_sz, "%s", cand);
        }
    }
}

static void walk_mod_dir_locked(const char *base_dir, const char *rel_prefix, int mod_idx, int depth) {
    if (depth > MAX_WALK_DEPTH) return;
    DIR *d = opendir(base_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char full[2048];
        int fn = snprintf(full, sizeof(full), "%s/%s", base_dir, e->d_name);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        if (is_symlink_path(full)) continue;

        char rel[1024];
        int rn;
        if (rel_prefix[0]) rn = snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, e->d_name);
        else rn = snprintf(rel, sizeof(rel), "%s", e->d_name);
        if (rn <= 0 || (size_t)rn >= sizeof(rel)) continue;

        char rel_lower[1024];
        for (int i = 0; i <= rn; ++i) {
            rel_lower[i] = (rel[i] == '\\') ? '/' : (char)tolower((unsigned char)rel[i]);
        }

        if (is_dir_path(full)) {
            if (strcmp(rel_lower, "sce_module") == 0 || strcmp(rel_lower, "sce_sys") == 0 ||
                strcmp(rel_lower, "cheats") == 0 || strcmp(rel_lower, "patches") == 0) {
                continue;
            }
            walk_mod_dir_locked(full, rel, mod_idx, depth + 1);
        } else if (is_reg_file_path(full)) {
            if (is_blocked_rel_path(rel_lower)) continue;
            table_insert_locked(rel_lower, full, mod_idx);
        }
    }
    closedir(d);
}

typedef struct {
    char name[MOD_NAME_MAX];
    int enabled;
} DiscoveredMod;

static int cmp_mod_ci(const void *a, const void *b) {
    const DiscoveredMod *ma = (const DiscoveredMod *)a;
    const DiscoveredMod *mb = (const DiscoveredMod *)b;
    int r = strcasecmp(ma->name, mb->name);
    return r ? r : strcmp(ma->name, mb->name);
}

static int mod_has_patch_subdir(const char *dir) {
    char sub[1900];
    int n1 = snprintf(sub, sizeof(sub), "%s/cheats", dir);
    if (n1 > 0 && (size_t)n1 < sizeof(sub) && is_dir_path(sub)) return 1;
    int n2 = snprintf(sub, sizeof(sub), "%s/patches", dir);
    if (n2 > 0 && (size_t)n2 < sizeof(sub) && is_dir_path(sub)) return 1;
    return 0;
}

void runtime_mods_init(const char *user_dir, const char *title_id) {
    /* Unregister resolver first and acquire exclusive rwlock so concurrent readers can never
     * observe freed or partially rebuilt hash table entries even on re-initialization. */
    runtime_file_set_mod_resolver(NULL);
    pthread_rwlock_wrlock(&g_mods_rwlock);
    table_clear_locked();

    const char *tr = bb_env("BB_MOD_TRACE");
    g_mod_trace = (tr && tr[0] == '1') ? 1 : 0;

    if (!title_id || !title_id[0] || !is_safe_folder_name(title_id)) {
        pthread_rwlock_unlock(&g_mods_rwlock);
        return;
    }

    char mods_root[1100];
    int mn = snprintf(mods_root, sizeof(mods_root), "%s/mods/%s",
                      (user_dir && user_dir[0]) ? user_dir : "user", title_id);
    if (mn <= 0 || (size_t)mn >= sizeof(mods_root) || !is_dir_path(mods_root)) {
        pthread_rwlock_unlock(&g_mods_rwlock);
        return;
    }

    /* 1. Discover all immediate subdirectories in <user_dir>/mods/<TITLE_ID>/ */
    DiscoveredMod found[MAX_MODS];
    int found_count = 0;
    DIR *d = opendir(mods_root);
    if (!d) {
        pthread_rwlock_unlock(&g_mods_rwlock);
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL && found_count < MAX_MODS) {
        if (!is_safe_folder_name(e->d_name)) continue;
        char sub[1800];
        int n = snprintf(sub, sizeof(sub), "%s/%s", mods_root, e->d_name);
        if (n > 0 && (size_t)n < sizeof(sub) && is_dir_path(sub)) {
            snprintf(found[found_count].name, sizeof(found[found_count].name), "%s", e->d_name);
            found[found_count].enabled = 1;
            ++found_count;
        }
    }
    closedir(d);

    if (found_count == 0) {
        pthread_rwlock_unlock(&g_mods_rwlock);
        return;
    }
    if (found_count > 1) qsort(found, (size_t)found_count, sizeof(DiscoveredMod), cmp_mod_ci);

    /* 2. Apply load order & enable flags from mods.ini (top = highest priority). */
    DiscoveredMod ordered[MAX_MODS];
    int ordered_count = 0;
    int used[MAX_MODS];
    memset(used, 0, sizeof(used));

    char ini_path[1200];
    int in = snprintf(ini_path, sizeof(ini_path), "%s/mods.ini", mods_root);
    if (in > 0 && (size_t)in < sizeof(ini_path)) {
        FILE *f = fopen(ini_path, "r");
        if (f) {
            char line[512];
            while (fgets(line, sizeof(line), f) && ordered_count < MAX_MODS) {
                size_t len = strlen(line);
                while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) line[--len] = '\0';
                if (len == 0 || line[0] == '#' || line[0] == ';') continue;
                char *eq = strrchr(line, '=');
                if (!eq || eq == line) continue;
                *eq = '\0';
                int en = atoi(eq + 1) != 0;
                for (int i = 0; i < found_count; ++i) {
                    if (!used[i] && strcmp(found[i].name, line) == 0) {
                        ordered[ordered_count] = found[i];
                        ordered[ordered_count].enabled = en;
                        ++ordered_count;
                        used[i] = 1;
                        break;
                    }
                }
            }
            fclose(f);
        }
    }
    for (int i = 0; i < found_count && ordered_count < MAX_MODS; ++i) {
        if (!used[i]) ordered[ordered_count++] = found[i];
    }

    /* 3. Index all files of enabled mods in priority order (first-wins). */
    for (int i = 0; i < ordered_count && g_active_mods < MAX_MODS; ++i) {
        if (!ordered[i].enabled) continue;
        char mod_dir[1800], content_root[1800];
        int n = snprintf(mod_dir, sizeof(mod_dir), "%s/%s", mods_root, ordered[i].name);
        if (n <= 0 || (size_t)n >= sizeof(mod_dir)) continue;
        find_mod_content_root(mod_dir, title_id, 0, content_root, sizeof(content_root));
        int slot = g_active_mods;
        memcpy(g_mod_names[slot], ordered[i].name, sizeof(g_mod_names[slot]));
        g_mod_names[slot][sizeof(g_mod_names[slot]) - 1] = '\0';
        snprintf(g_mod_dirs[slot], sizeof(g_mod_dirs[slot]), "%s", mod_dir);
        snprintf(g_mod_roots[slot], sizeof(g_mod_roots[slot]), "%s", content_root);
        size_t before = g_table_count;
        walk_mod_dir_locked(content_root, "", slot, 0);
        int has_patches = mod_has_patch_subdir(content_root) ||
                          (strcmp(content_root, mod_dir) != 0 && mod_has_patch_subdir(mod_dir));
        if (g_table_count > before || has_patches) {
            ++g_active_mods;
            printf("Mods (%s): [%d] %s (%zu file%s%s)\n", title_id, g_active_mods,
                   ordered[i].name, g_table_count - before, (g_table_count - before == 1) ? "" : "s",
                   has_patches ? " + bundled patches" : "");
        } else {
            printf("Mods (%s): '%s' enabled but contributed 0 override files\n", title_id, ordered[i].name);
        }
    }

    int register_resolver = (g_table_count > 0);
    if (register_resolver) {
        printf("Mods (%s): %d active, %zu overridden file%s%s\n",
               title_id, g_active_mods, g_table_count, (g_table_count == 1) ? "" : "s",
               g_conflicts ? " (priority conflicts resolved)" : "");
    }
    pthread_rwlock_unlock(&g_mods_rwlock);
    if (register_resolver) runtime_file_set_mod_resolver(runtime_mods_resolve);
}

int runtime_mods_resolve(const char *rel_path, char *out, size_t out_size) {
    if (!rel_path || !out || out_size == 0) return 0;

    /* Normalize path segment-by-segment: lowercase, collapse slashes, drop ".", reject "..". */
    char norm[1024];
    size_t j = 0;
    const char *p = rel_path;
    while (*p) {
        while (*p == '/' || *p == '\\') ++p;
        if (!*p) break;
        const char *seg_start = p;
        while (*p && *p != '/' && *p != '\\') ++p;
        size_t seg_len = (size_t)(p - seg_start);
        if (seg_len == 1 && seg_start[0] == '.') continue;
        if (seg_len == 2 && seg_start[0] == '.' && seg_start[1] == '.') return 0;
        if (j > 0) {
            if (j + 1 >= sizeof(norm)) return 0;
            norm[j++] = '/';
        }
        if (j + seg_len >= sizeof(norm)) return 0;
        for (size_t k = 0; k < seg_len; ++k) {
            norm[j++] = (char)tolower((unsigned char)seg_start[k]);
        }
    }
    if (j == 0) return 0;
    norm[j] = '\0';

    int res = 0;
    pthread_rwlock_rdlock(&g_mods_rwlock);
    if (g_table && g_table_cap > 0) {
        size_t idx = (size_t)(fnv1a_lower(norm) & (g_table_cap - 1u));
        while (g_table[idx].rel_lower) {
            if (strcmp(g_table[idx].rel_lower, norm) == 0) {
                size_t hlen = strlen(g_table[idx].host_path);
                if (hlen >= out_size) {
                    res = -1; /* Matched, but caller buffer too small (ENAMETOOLONG) */
                } else {
                    memcpy(out, g_table[idx].host_path, hlen + 1);
                    if (g_mod_trace && __atomic_fetch_add(&g_trace_logged, 1, __ATOMIC_RELAXED) < 64) {
                        printf("Mods: [%s] /app0/%s -> %s\n",
                               g_mod_names[g_table[idx].mod_idx], norm, out);
                    }
                    res = 1;
                }
                break;
            }
            idx = (idx + 1u) & (g_table_cap - 1u);
        }
    }
    pthread_rwlock_unlock(&g_mods_rwlock);
    return res;
}

int runtime_mods_active_count(void) {
    pthread_rwlock_rdlock(&g_mods_rwlock);
    int n = g_active_mods;
    pthread_rwlock_unlock(&g_mods_rwlock);
    return n;
}

size_t runtime_mods_file_count(void) {
    pthread_rwlock_rdlock(&g_mods_rwlock);
    size_t n = g_table_count;
    pthread_rwlock_unlock(&g_mods_rwlock);
    return n;
}

int runtime_mods_active_info(int index, char *name_out, size_t name_sz,
                             char *dir_out, size_t dir_sz,
                             char *root_out, size_t root_sz) {
    pthread_rwlock_rdlock(&g_mods_rwlock);
    if (index < 0 || index >= g_active_mods) {
        pthread_rwlock_unlock(&g_mods_rwlock);
        return 0;
    }
    if (name_out && name_sz > 0) snprintf(name_out, name_sz, "%s", g_mod_names[index]);
    if (dir_out && dir_sz > 0) snprintf(dir_out, dir_sz, "%s", g_mod_dirs[index]);
    if (root_out && root_sz > 0) snprintf(root_out, root_sz, "%s", g_mod_roots[index]);
    pthread_rwlock_unlock(&g_mods_rwlock);
    return 1;
}

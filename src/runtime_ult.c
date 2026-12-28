// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
/* libSceUlt (User-Level Threading) backed by a persistent pool of guest pthreads.
 * Gintama Rumble dispatches ulthreads (e.g. Effect_MainSync_Thread) every frame;
 * reusing pre-spawned guest worker threads avoids per-frame OS thread creation
 * and low-memory stack leaks while giving every job a valid PS4 TCB/TLS + low stack. */
#define _GNU_SOURCE
#include "runtime.h"
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ULT_OK 0
#define ULT_ERROR_INVALID ((int32_t)0x80470002)
#define ULT_ERROR_BUSY ((int32_t)0x80470003)

#define ULT_MAX_WORKERS 32
#define ULT_MAX_JOBS 256

typedef int32_t (ABI *UltEntry)(uint64_t arg);

typedef struct UltJob {
    UltEntry entry;
    uint64_t arg;
    int32_t exit_code;
    int in_use;
    int finished;
    struct UltJob *next;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} UltJob;

typedef struct {
    uint32_t magic;
    uint32_t worker_count;
    uint32_t idle_workers;
    int shutdown;
    void *workers[ULT_MAX_WORKERS];
    pthread_mutex_t q_mu;
    pthread_cond_t q_cv;
    UltJob *q_head;
    UltJob *q_tail;
    UltJob jobs[ULT_MAX_JOBS];
} UltRuntime;

static UltRuntime *default_runtime;
static pthread_mutex_t global_mu = PTHREAD_MUTEX_INITIALIZER;

static void *ABI ult_worker_main(void *opaque) {
    UltRuntime *rt = (UltRuntime *)opaque;
    for (;;) {
        pthread_mutex_lock(&rt->q_mu);
        rt->idle_workers++;
        while (!rt->q_head && !rt->shutdown) {
            pthread_cond_wait(&rt->q_cv, &rt->q_mu);
        }
        rt->idle_workers--;
        if (rt->shutdown && !rt->q_head) {
            pthread_mutex_unlock(&rt->q_mu);
            break;
        }
        UltJob *job = rt->q_head;
        rt->q_head = job->next;
        if (!rt->q_head) rt->q_tail = NULL;
        job->next = NULL;
        pthread_mutex_unlock(&rt->q_mu);

        int32_t res = job->entry ? job->entry(job->arg) : 0;

        pthread_mutex_lock(&job->mu);
        job->exit_code = res;
        job->finished = 1;
        pthread_cond_broadcast(&job->cv);
        pthread_mutex_unlock(&job->mu);
    }
    return NULL;
}

static ABI int32_t ult_init(void) { return ULT_OK; }
static ABI int32_t ult_finalize(void) { return ULT_OK; }

static ABI uint64_t ult_runtime_work_area_size(uint32_t max_ulthreads, uint32_t max_workers) {
    (void)max_ulthreads;
    (void)max_workers;
    return 4096;
}

static ABI int32_t ult_runtime_create(void *runtime_out, const char *name, uint32_t max_ulthreads,
                                      uint32_t max_workers, void *work_area,
                                      const void *opt_param, uint64_t build_ver) {
    (void)max_ulthreads;
    (void)work_area;
    (void)opt_param;
    (void)build_ver;
    if (!runtime_out) return ULT_ERROR_INVALID;

    UltRuntime *rt = (UltRuntime *)calloc(1, sizeof(*rt));
    if (!rt) return ULT_ERROR_INVALID;
    rt->magic = 0x554C5452u;
    pthread_mutex_init(&rt->q_mu, NULL);
    pthread_cond_init(&rt->q_cv, NULL);
    for (int i = 0; i < ULT_MAX_JOBS; ++i) {
        pthread_mutex_init(&rt->jobs[i].mu, NULL);
        pthread_cond_init(&rt->jobs[i].cv, NULL);
    }

    /* Spawn initial persistent workers matching the game's requested worker count (clamped safely). */
    uint32_t n = max_workers;
    if (n < 6) n = 6;
    if (n > 8) n = 8;
    for (uint32_t i = 0; i < n; ++i) {
        char wname[32];
        snprintf(wname, sizeof(wname), "UltWorker%u", i);
        if (runtime_thread_spawn(&rt->workers[i], ult_worker_main, rt, 512 * 1024, wname) == 0) {
            rt->worker_count++;
        }
    }

    memset(runtime_out, 0, 64);
    memcpy(runtime_out, &rt, sizeof(rt));
    pthread_mutex_lock(&global_mu);
    if (!default_runtime) default_runtime = rt;
    pthread_mutex_unlock(&global_mu);

    printf("Runtime: Ult runtime '%s' created (%u persistent workers)\n", name ? name : "ult", rt->worker_count);
    return ULT_OK;
}

static ABI int32_t ult_runtime_destroy(void *runtime_in) {
    if (!runtime_in) return ULT_OK;
    UltRuntime *rt = NULL;
    memcpy(&rt, runtime_in, sizeof(rt));
    if (!rt || rt->magic != 0x554C5452u) return ULT_OK;

    pthread_mutex_lock(&rt->q_mu);
    rt->shutdown = 1;
    pthread_cond_broadcast(&rt->q_cv);
    pthread_mutex_unlock(&rt->q_mu);

    for (uint32_t i = 0; i < rt->worker_count; ++i) {
        if (rt->workers[i]) runtime_thread_join_spawned(rt->workers[i], NULL);
    }
    for (int i = 0; i < ULT_MAX_JOBS; ++i) {
        pthread_cond_destroy(&rt->jobs[i].cv);
        pthread_mutex_destroy(&rt->jobs[i].mu);
    }
    pthread_cond_destroy(&rt->q_cv);
    pthread_mutex_destroy(&rt->q_mu);

    pthread_mutex_lock(&global_mu);
    if (default_runtime == rt) default_runtime = NULL;
    pthread_mutex_unlock(&global_mu);

    rt->magic = 0;
    free(rt);
    memset(runtime_in, 0, sizeof(rt));
    return ULT_OK;
}

static ABI int32_t ult_opt_param_init(void *opt_param, uint64_t build_ver) {
    (void)build_ver;
    if (!opt_param) return ULT_ERROR_INVALID;
    memset(opt_param, 0, 64);
    return ULT_OK;
}

typedef struct {
    UltRuntime *rt;
    UltJob *job;
} UltHandle;

static ABI int32_t ult_create(void *ulthread, const char *name, UltEntry entry, uint64_t arg,
                              void *context, uint64_t context_size, void *runtime_in,
                              const void *opt_param, uint64_t build_ver) {
    (void)name;
    (void)context;
    (void)context_size;
    (void)opt_param;
    (void)build_ver;
    if (!ulthread || !entry) return ULT_ERROR_INVALID;

    UltRuntime *rt = NULL;
    if (runtime_in) memcpy(&rt, runtime_in, sizeof(rt));
    if (!rt || rt->magic != 0x554C5452u) rt = default_runtime;
    if (!rt) return ULT_ERROR_INVALID;

    pthread_mutex_lock(&rt->q_mu);
    UltJob *job = NULL;
    for (int i = 0; i < ULT_MAX_JOBS; ++i) {
        if (!rt->jobs[i].in_use) {
            job = &rt->jobs[i];
            job->in_use = 1;
            job->finished = 0;
            job->exit_code = 0;
            job->entry = entry;
            job->arg = arg;
            job->next = NULL;
            break;
        }
    }
    if (!job) {
        pthread_mutex_unlock(&rt->q_mu);
        return ULT_ERROR_BUSY;
    }
    if (rt->q_tail) {
        rt->q_tail->next = job;
        rt->q_tail = job;
    } else {
        rt->q_head = rt->q_tail = job;
    }
    int need_worker = (rt->idle_workers == 0 && rt->worker_count < ULT_MAX_WORKERS);
    uint32_t new_idx = rt->worker_count;
    if (need_worker) rt->worker_count++;
    pthread_cond_signal(&rt->q_cv);
    pthread_mutex_unlock(&rt->q_mu);

    if (need_worker) {
        char wname[32];
        snprintf(wname, sizeof(wname), "UltWorker%u", new_idx);
        if (runtime_thread_spawn(&rt->workers[new_idx], ult_worker_main, rt, 512 * 1024, wname) != 0) {
            rt->workers[new_idx] = NULL;
        }
    }

    UltHandle h = {rt, job};
    memcpy(ulthread, &h, sizeof(h));
    return ULT_OK;
}

static ABI int32_t ult_join(void *ulthread, int32_t *status) {
    if (!ulthread) return ULT_ERROR_INVALID;
    UltHandle h = {0};
    memcpy(&h, ulthread, sizeof(h));
    if (!h.rt || !h.job || h.rt->magic != 0x554C5452u) return ULT_ERROR_INVALID;

    UltJob *job = h.job;
    pthread_mutex_lock(&job->mu);
    while (!job->finished) {
        pthread_cond_wait(&job->cv, &job->mu);
    }
    int32_t res = job->exit_code;
    pthread_mutex_unlock(&job->mu);

    pthread_mutex_lock(&h.rt->q_mu);
    job->in_use = 0;
    pthread_mutex_unlock(&h.rt->q_mu);

    if (status) *status = res;
    memset(ulthread, 0, sizeof(h));
    return ULT_OK;
}

static ABI int32_t ult_try_join(void *ulthread, int32_t *status) {
    if (!ulthread) return ULT_ERROR_INVALID;
    UltHandle h = {0};
    memcpy(&h, ulthread, sizeof(h));
    if (!h.rt || !h.job || h.rt->magic != 0x554C5452u) return ULT_ERROR_INVALID;

    pthread_mutex_lock(&h.job->mu);
    int done = h.job->finished;
    pthread_mutex_unlock(&h.job->mu);
    if (!done) return ULT_ERROR_BUSY;
    return ult_join(ulthread, status);
}

static ABI int32_t ult_yield(void) {
    sched_yield();
    return ULT_OK;
}

static ABI int32_t ult_exit(int32_t status) {
    runtime_thread_exit((void *)(intptr_t)status);
}

static const RuntimeExport exports[] = {
    {"sceUltInitialize", ult_init},
    {"sceUltFinalize", ult_finalize},
    {"sceUltUlthreadRuntimeGetWorkAreaSize", ult_runtime_work_area_size},
    {"_sceUltUlthreadRuntimeCreate", ult_runtime_create},
    {"sceUltUlthreadRuntimeDestroy", ult_runtime_destroy},
    {"_sceUltUlthreadOptParamInitialize", ult_opt_param_init},
    {"_sceUltUlthreadCreate", ult_create},
    {"sceUltUlthreadJoin", ult_join},
    {"sceUltUlthreadTryJoin", ult_try_join},
    {"sceUltUlthreadYield", ult_yield},
    {"sceUltUlthreadExit", ult_exit},
};

uintptr_t runtime_ult_resolve(const char *name) { return RUNTIME_LOOKUP(exports, name); }

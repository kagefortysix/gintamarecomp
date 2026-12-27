// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
/* Minimal libSceNgs2 (Next-Gen Sound 2) HLE runtime for Gintama Rumble.
 * Manages system/rack/voice handles, parses WAV/AT9 waveform headers, and renders
 * clean silence into the guest output buffer until full DSP mixing is wired up. */
#define _GNU_SOURCE
#include "runtime.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NGS2_OK 0
#define NGS2_ERR_INVALID_ARG ((int32_t)0x80660002)

typedef struct {
    void *data;
    uint64_t size;
} Ngs2BufferInfo;

typedef struct {
    void *buffer;
    uint64_t buffer_size;
    uint32_t waveform_type;
    uint32_t num_channels;
} Ngs2RenderBufferInfo;

typedef struct {
    uint32_t magic;
    uint32_t id;
    uint32_t max_voices;
    uint32_t rack_id;
    void *buf_data;
    uint64_t buf_size;
} Ngs2Rack;

typedef struct {
    uint32_t magic;
    uint32_t sample_rate;
    uint32_t grain_samples;
    void *buf_data;
    uint64_t buf_size;
} Ngs2System;

/* Minimal SceNgs2WaveformFormat / Info layout (matches PS4 SDK SceNgs2WaveformInfo). */
typedef struct {
    uint32_t type;        /* 1 = PCM, 2 = AT9, etc. */
    uint32_t num_channels;
    uint32_t sample_rate;
    uint32_t config_data;
    uint32_t frame_size;
    uint32_t samples_per_frame;
    uint32_t reserved[2];
} Ngs2WaveFormat;

typedef struct {
    Ngs2WaveFormat format;
    uint32_t data_offset;
    uint32_t data_size;
    uint32_t num_blocks;
    uint32_t samples_per_block;
    uint32_t loop_begin_pos;
    uint32_t loop_end_pos;
    uint32_t num_samples;
    uint32_t reserved;
} Ngs2WaveInfo;

static pthread_mutex_t ngs2_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t next_rack_id = 1;

static ABI int32_t ngs2_sys_query_size(const void *option, Ngs2BufferInfo *out_info) {
    (void)option;
    if (!out_info) return NGS2_ERR_INVALID_ARG;
    out_info->data = NULL;
    out_info->size = 64 * 1024;
    return NGS2_OK;
}

static ABI int32_t ngs2_sys_create(const void *option, const Ngs2BufferInfo *buf_info, uintptr_t *out_handle) {
    (void)option;
    if (!out_handle) return NGS2_ERR_INVALID_ARG;
    void *buf = buf_info ? buf_info->data : NULL;
    uint64_t buf_size = buf_info ? buf_info->size : 0;
    Ngs2System *sys = (buf && buf_size >= sizeof(Ngs2System)) ? (Ngs2System *)buf
                                                              : (Ngs2System *)calloc(1, sizeof(Ngs2System));
    if (!sys) return NGS2_ERR_INVALID_ARG;
    sys->magic = 0x4E475332u;
    sys->sample_rate = 48000;
    sys->grain_samples = 256;
    sys->buf_data = buf;
    sys->buf_size = buf_size;
    *out_handle = (uintptr_t)sys;
    puts("Runtime: Ngs2 system created (silent stub)");
    return NGS2_OK;
}

static ABI int32_t ngs2_sys_destroy(uintptr_t handle, Ngs2BufferInfo *out_info) {
    if (out_info) {
        if (handle) {
            const Ngs2System *sys = (const Ngs2System *)handle;
            out_info->data = sys->buf_data;
            out_info->size = sys->buf_size;
        } else {
            out_info->data = NULL;
            out_info->size = 0;
        }
    }
    return NGS2_OK;
}

static ABI int32_t ngs2_sys_render(uintptr_t handle, const Ngs2RenderBufferInfo *infos, uint32_t num_infos) {
    (void)handle;
    if (!infos || num_infos == 0) return NGS2_OK;
    if (num_infos > 16) num_infos = 16;
    for (uint32_t i = 0; i < num_infos; ++i) {
        if (infos[i].buffer && infos[i].buffer_size && infos[i].buffer_size <= (16u << 20)) {
            runtime_memory_prepare_cpu_write((uintptr_t)infos[i].buffer, infos[i].buffer_size);
            memset(infos[i].buffer, 0, (size_t)infos[i].buffer_size);
            runtime_memory_note_cpu_write((uintptr_t)infos[i].buffer, infos[i].buffer_size);
        }
    }
    return NGS2_OK;
}

static ABI int32_t ngs2_rack_query_size(uint32_t rack_id, const void *option, Ngs2BufferInfo *out_info) {
    (void)rack_id;
    (void)option;
    if (!out_info) return NGS2_ERR_INVALID_ARG;
    out_info->data = NULL;
    out_info->size = 64 * 1024;
    return NGS2_OK;
}

static ABI int32_t ngs2_rack_create(uintptr_t sys, uint32_t rack_id, const void *option,
                                    const Ngs2BufferInfo *buf_info, uintptr_t *out_handle) {
    (void)sys;
    (void)option;
    if (!out_handle) return NGS2_ERR_INVALID_ARG;
    void *buf = buf_info ? buf_info->data : NULL;
    uint64_t buf_size = buf_info ? buf_info->size : 0;
    Ngs2Rack *rack = (buf && buf_size >= sizeof(Ngs2Rack)) ? (Ngs2Rack *)buf
                                                           : (Ngs2Rack *)calloc(1, sizeof(Ngs2Rack));
    if (!rack) return NGS2_ERR_INVALID_ARG;
    pthread_mutex_lock(&ngs2_lock);
    uint32_t id = next_rack_id++;
    pthread_mutex_unlock(&ngs2_lock);
    rack->magic = 0x5241434Bu;
    rack->id = id;
    rack->rack_id = rack_id;
    rack->max_voices = 64;
    rack->buf_data = buf;
    rack->buf_size = buf_size;
    *out_handle = (uintptr_t)rack;
    return NGS2_OK;
}

static ABI int32_t ngs2_rack_destroy(uintptr_t rack_handle, Ngs2BufferInfo *out_info) {
    if (out_info) {
        if (rack_handle) {
            const Ngs2Rack *rack = (const Ngs2Rack *)rack_handle;
            out_info->data = rack->buf_data;
            out_info->size = rack->buf_size;
        } else {
            out_info->data = NULL;
            out_info->size = 0;
        }
    }
    return NGS2_OK;
}

static ABI int32_t ngs2_rack_get_voice(uintptr_t rack_handle, uint32_t voice_id, uintptr_t *out_voice) {
    if (!rack_handle || !out_voice) return NGS2_ERR_INVALID_ARG;
    /* Encode a deterministic non-zero handle from rack pointer + voice index. */
    *out_voice = (rack_handle & ~UINT64_C(0xFF)) | ((uint64_t)(voice_id + 1) & 0xFFu);
    return NGS2_OK;
}

static ABI int32_t ngs2_voice_control(uintptr_t voice_handle, const void *param) {
    (void)voice_handle;
    (void)param;
    return NGS2_OK;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static ABI int32_t ngs2_parse_waveform_data(const void *data, uint64_t data_size, Ngs2WaveInfo *info) {
    if (!data || !info) return NGS2_ERR_INVALID_ARG;
    memset(info, 0, sizeof(*info));
    /* Safe defaults */
    info->format.type = 1;
    info->format.num_channels = 2;
    info->format.sample_rate = 48000;
    info->format.frame_size = 4;
    info->format.samples_per_frame = 1;
    info->data_offset = 0;
    info->data_size = (uint32_t)data_size;
    info->num_blocks = 1;
    info->samples_per_block = 1;
    info->num_samples = (uint32_t)(data_size / 4);

    const uint8_t *b = (const uint8_t *)data;
    if (data_size >= 44 && memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "WAVE", 4) == 0) {
        uint64_t pos = 12;
        while (pos + 8 <= data_size) {
            uint32_t csize = rd32(b + pos + 4);
            if (pos + 8 + csize > data_size) break;
            if (memcmp(b + pos, "fmt ", 4) == 0 && csize >= 16) {
                uint16_t tag = rd16(b + pos + 8);
                uint16_t ch = rd16(b + pos + 10);
                uint32_t sr = rd32(b + pos + 12);
                uint16_t align = rd16(b + pos + 20);
                info->format.num_channels = ch ? ch : 2;
                info->format.sample_rate = sr ? sr : 48000;
                info->format.frame_size = align ? align : 4;
                if (tag == 0xFFFE && csize >= 48) {
                    /* ATRAC9 WAVEFORMATEXTENSIBLE */
                    info->format.type = 2;
                    info->format.config_data = rd32(b + pos + 44);
                } else {
                    info->format.type = 1;
                }
            } else if (memcmp(b + pos, "data", 4) == 0) {
                info->data_offset = (uint32_t)(pos + 8);
                info->data_size = csize;
                if (info->format.frame_size) {
                    info->num_blocks = csize / info->format.frame_size;
                    info->num_samples = info->num_blocks * info->format.samples_per_frame;
                }
            } else if (memcmp(b + pos, "fact", 4) == 0 && csize >= 4) {
                info->num_samples = rd32(b + pos + 8);
            }
            pos += 8 + csize + (csize & 1u);
        }
    }
    return NGS2_OK;
}

static const RuntimeExport exports[] = {
    {"sceNgs2SystemQueryBufferSize", ngs2_sys_query_size},
    {"sceNgs2SystemCreate", ngs2_sys_create},
    {"sceNgs2SystemDestroy", ngs2_sys_destroy},
    {"sceNgs2SystemRender", ngs2_sys_render},
    {"sceNgs2RackQueryBufferSize", ngs2_rack_query_size},
    {"sceNgs2RackCreate", ngs2_rack_create},
    {"sceNgs2RackDestroy", ngs2_rack_destroy},
    {"sceNgs2RackGetVoiceHandle", ngs2_rack_get_voice},
    {"sceNgs2VoiceControl", ngs2_voice_control},
    {"sceNgs2ParseWaveformData", ngs2_parse_waveform_data},
};

uintptr_t runtime_ngs2_resolve(const char *name) { return RUNTIME_LOOKUP(exports, name); }

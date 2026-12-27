/* SPDX-License-Identifier: MIT */
#ifndef VITAGCM_MEM_H
#define VITAGCM_MEM_H

#include "vitagcm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum VgcmArDmaDir {
    VGCM_AR_MRAM_TO_ARAM = 0,
    VGCM_AR_ARAM_TO_MRAM = 1,
} VgcmArDmaDir;

typedef struct VgcmMemConfig {
    uint32_t mem1_size;      /* 0 => default 24 MiB */
    uint32_t aram_size;      /* 0 => default 16 MiB */
    uint32_t arena_lo_start; /* Guest offset where OSAlloc arena begins (default 0x00400000) */
} VgcmMemConfig;

typedef struct VgcmMemStats {
    uint32_t mem1_size;
    uint32_t aram_size;
    uint32_t arena_used;
    uint32_t arena_peak;
    uint32_t ar_alloc_used;
    uint64_t ar_dma_count;
    uint64_t ar_dma_bytes;
} VgcmMemStats;

typedef struct VgcmMem VgcmMem;

/** Create a GameCube MEM1 + ARAM memory mirror (allocated via SceSysmem on Vita). */
VgcmMem *vgcm_mem_create(const VgcmMemConfig *cfg);

/** Destroy memory mirror and release kernel/host blocks. */
void vgcm_mem_destroy(VgcmMem *mem);

/** Translate a GameCube guest address (`0x80xxxxxx`, `0xC0xxxxxx`, or physical offset) to host pointer. */
void *vgcm_mem1_ptr(VgcmMem *mem, uint32_t gc_addr, uint32_t access_len);

/** Return raw pointer into the ARAM mirror (`aram_addr` is byte offset in `[0, aram_size)`). */
void *vgcm_aram_ptr(VgcmMem *mem, uint32_t aram_addr, uint32_t access_len);

/** Perform synchronous `ARStartDMA` between MEM1 and ARAM (32-byte alignment recommended, unaligned safe). */
VgcmResult vgcm_ar_dma(VgcmMem *mem, VgcmArDmaDir dir,
                       uint32_t mainmem_addr, uint32_t aram_addr, uint32_t length);

/** Simple bump allocator inside ARAM (`ARAlloc` equivalent); returns ARAM offset or `UINT32_MAX` on OOM. */
uint32_t vgcm_ar_alloc(VgcmMem *mem, uint32_t size_bytes);
void     vgcm_ar_reset(VgcmMem *mem);

/** Simple 32-byte-aligned bump/free-list arena inside MEM1 (`OSAlloc` equivalent); returns `0x80xxxxxx` guest addr or 0. */
uint32_t vgcm_arena_alloc(VgcmMem *mem, uint32_t size_bytes, uint32_t align);
void     vgcm_arena_reset(VgcmMem *mem);

/** Retrieve live memory & DMA telemetry. */
void vgcm_mem_get_stats(const VgcmMem *mem, VgcmMemStats *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* VITAGCM_MEM_H */

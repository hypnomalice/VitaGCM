/* SPDX-License-Identifier: MIT */
#include <vitagcm/vitagcm_mem.h>
#include <stdlib.h>
#include <string.h>

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
#include <psp2/kernel/dmac.h>
#include <psp2/kernel/sysmem.h>
#endif

#define VGCM_DMAC_THRESHOLD 16384u

struct VgcmMem {
    uint8_t *mem1;
    uint8_t *aram;
    uint32_t mem1_size;
    uint32_t aram_size;
    uint32_t arena_start;
    uint32_t arena_cursor;
    uint32_t arena_peak;
    uint32_t ar_cursor;
    uint64_t ar_dma_count;
    uint64_t ar_dma_bytes;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID   mem1_uid;
    SceUID   aram_uid;
#endif
};

static bool align_up_u32_checked(uint32_t val, uint32_t align, uint32_t *out) {
    if (align < 4u) align = 4u;
    if (val > UINT32_MAX - (align - 1u)) return false;
    uint32_t mask = align - 1u;
    if ((align & mask) != 0u) {
        uint64_t res = (((uint64_t)val + (uint64_t)align - 1ull) / (uint64_t)align) * (uint64_t)align;
        if (res > UINT32_MAX) return false;
        *out = (uint32_t)res;
        return true;
    }
    *out = (val + mask) & ~mask;
    return true;
}

static uint8_t *alloc_block(const char *name, uint32_t size, void *uid_out) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    uint32_t aligned = 0u;
    if (!align_up_u32_checked(size, 4096u, &aligned)) {
        *(SceUID *)uid_out = -1;
        return NULL;
    }
    SceUID uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (int)aligned, NULL);
    if (uid < 0) {
        *(SceUID *)uid_out = -1;
        return NULL;
    }
    void *base = NULL;
    if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
        sceKernelFreeMemBlock(uid);
        *(SceUID *)uid_out = -1;
        return NULL;
    }
    memset(base, 0, size);
    *(SceUID *)uid_out = uid;
    return (uint8_t *)base;
#else
    (void)name;
    (void)uid_out;
    return (uint8_t *)calloc(1, size);
#endif
}

VgcmMem *vgcm_mem_create(const VgcmMemConfig *cfg) {
    VgcmMem *m = (VgcmMem *)calloc(1, sizeof(VgcmMem));
    if (!m) return NULL;

    m->mem1_size = (cfg && cfg->mem1_size > 0) ? cfg->mem1_size : VGCM_MEM1_SIZE_DEFAULT;
    m->aram_size = (cfg && cfg->aram_size > 0) ? cfg->aram_size : VGCM_ARAM_SIZE_DEFAULT;
    m->arena_start = (cfg && cfg->arena_lo_start > 0) ? cfg->arena_lo_start : 0x00400000u;
    if (m->arena_start >= m->mem1_size) {
        m->arena_start = m->mem1_size / 8u;
    }
    uint32_t aligned_arena = 0u;
    if (!align_up_u32_checked(m->arena_start, 32u, &aligned_arena) || aligned_arena > m->mem1_size) {
        aligned_arena = m->mem1_size & ~31u;
    }
    m->arena_start = aligned_arena;
    m->arena_cursor = m->arena_start;
    m->arena_peak = 0u;
    m->ar_cursor = 0u;

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    m->mem1_uid = -1;
    m->aram_uid = -1;
    m->mem1 = alloc_block("vgcm_mem1", m->mem1_size, &m->mem1_uid);
    m->aram = alloc_block("vgcm_aram", m->aram_size, &m->aram_uid);
#else
    m->mem1 = alloc_block("vgcm_mem1", m->mem1_size, NULL);
    m->aram = alloc_block("vgcm_aram", m->aram_size, NULL);
#endif

    if (!m->mem1 || !m->aram) {
        vgcm_mem_destroy(m);
        return NULL;
    }
    return m;
}

void vgcm_mem_destroy(VgcmMem *mem) {
    if (!mem) return;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (mem->mem1_uid >= 0) sceKernelFreeMemBlock(mem->mem1_uid);
    if (mem->aram_uid >= 0) sceKernelFreeMemBlock(mem->aram_uid);
#else
    free(mem->mem1);
    free(mem->aram);
#endif
    free(mem);
}

static bool gc_addr_to_offset(uint32_t gc_addr, uint32_t mem1_size, uint32_t *out_off) {
    uint32_t off = gc_addr;
    if (gc_addr >= VGCM_MEM1_BASE_UNCACHED) {
        off = gc_addr - VGCM_MEM1_BASE_UNCACHED;
    } else if (gc_addr >= VGCM_MEM1_BASE_CACHED) {
        off = gc_addr - VGCM_MEM1_BASE_CACHED;
    }
    if (off >= mem1_size) return false;
    *out_off = off;
    return true;
}

void *vgcm_mem1_ptr(VgcmMem *mem, uint32_t gc_addr, uint32_t access_len) {
    if (!mem || !mem->mem1) return NULL;
    uint32_t off = 0;
    if (!gc_addr_to_offset(gc_addr, mem->mem1_size, &off)) return NULL;
    if (access_len > mem->mem1_size - off) return NULL;
    return mem->mem1 + off;
}

void *vgcm_aram_ptr(VgcmMem *mem, uint32_t aram_addr, uint32_t access_len) {
    if (!mem || !mem->aram) return NULL;
    if (aram_addr >= mem->aram_size) return NULL;
    if (access_len > mem->aram_size - aram_addr) return NULL;
    return mem->aram + aram_addr;
}

VgcmResult vgcm_ar_dma(VgcmMem *mem, VgcmArDmaDir dir,
                       uint32_t mainmem_addr, uint32_t aram_addr, uint32_t length) {
    if (!mem) return VGCM_ERR_INVALID_ARG;
    if (length == 0u) return VGCM_OK;
    void *mp = vgcm_mem1_ptr(mem, mainmem_addr, length);
    void *ap = vgcm_aram_ptr(mem, aram_addr, length);
    if (!mp || !ap) return VGCM_ERR_OUT_OF_RANGE;

    void *dst_p = NULL;
    const void *src_p = NULL;
    if (dir == VGCM_AR_MRAM_TO_ARAM) {
        dst_p = ap;
        src_p = mp;
    } else if (dir == VGCM_AR_ARAM_TO_MRAM) {
        dst_p = mp;
        src_p = ap;
    } else {
        return VGCM_ERR_INVALID_ARG;
    }

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (length >= VGCM_DMAC_THRESHOLD &&
        ((((uintptr_t)dst_p | (uintptr_t)src_p) & 3u) == 0u)) {
        sceDmacMemcpy(dst_p, src_p, length);
    } else {
        memcpy(dst_p, src_p, length);
    }
#else
    memcpy(dst_p, src_p, length);
#endif

    mem->ar_dma_count++;
    mem->ar_dma_bytes += (uint64_t)length;
    return VGCM_OK;
}

uint32_t vgcm_ar_alloc(VgcmMem *mem, uint32_t size_bytes) {
    if (!mem || size_bytes == 0u) return UINT32_MAX;
    uint32_t aligned = 0u;
    if (!align_up_u32_checked(size_bytes, 32u, &aligned)) return UINT32_MAX;
    if (mem->ar_cursor >= mem->aram_size || aligned > mem->aram_size - mem->ar_cursor) {
        return UINT32_MAX;
    }
    uint32_t addr = mem->ar_cursor;
    mem->ar_cursor += aligned;
    return addr;
}

void vgcm_ar_reset(VgcmMem *mem) {
    if (mem) mem->ar_cursor = 0u;
}

uint32_t vgcm_arena_alloc(VgcmMem *mem, uint32_t size_bytes, uint32_t align) {
    if (!mem || size_bytes == 0u) return 0u;
    if (align < 32u) align = 32u;
    uint32_t aligned_start = 0u;
    if (!align_up_u32_checked(mem->arena_cursor, align, &aligned_start)) return 0u;
    if (aligned_start >= mem->mem1_size || size_bytes > mem->mem1_size - aligned_start) {
        return 0u;
    }
    mem->arena_cursor = aligned_start + size_bytes;
    uint32_t used = mem->arena_cursor - mem->arena_start;
    if (used > mem->arena_peak) mem->arena_peak = used;
    return VGCM_MEM1_BASE_CACHED + aligned_start;
}

void vgcm_arena_reset(VgcmMem *mem) {
    if (mem) mem->arena_cursor = mem->arena_start;
}

void vgcm_mem_get_stats(const VgcmMem *mem, VgcmMemStats *out_stats) {
    if (!mem || !out_stats) return;
    out_stats->mem1_size = mem->mem1_size;
    out_stats->aram_size = mem->aram_size;
    out_stats->arena_used = mem->arena_cursor - mem->arena_start;
    out_stats->arena_peak = mem->arena_peak;
    out_stats->ar_alloc_used = mem->ar_cursor;
    out_stats->ar_dma_count = mem->ar_dma_count;
    out_stats->ar_dma_bytes = mem->ar_dma_bytes;
}

/* SPDX-License-Identifier: MIT */
#ifndef VITAGCM_TYPES_H
#define VITAGCM_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Standard Nintendo GameCube hardware constants */
#define VGCM_MEM1_SIZE_DEFAULT   (24u * 1024u * 1024u)  /* 24 MiB main RAM */
#define VGCM_ARAM_SIZE_DEFAULT   (16u * 1024u * 1024u)  /* 16 MiB auxiliary RAM */
#define VGCM_MEM1_BASE_CACHED    0x80000000u
#define VGCM_MEM1_BASE_UNCACHED  0xC0000000u
#define VGCM_DISC_MAGIC_GC       0xC2339F3Du
#define VGCM_DISC_MAGIC_WII      0x5D1C9EA3u
#define VGCM_DVD_HEADER_SIZE     0x440u
#define VGCM_CARD_SECTOR_SIZE    8192u
#define VGCM_CARD_MAX_BLOCKS     251u   /* Standard 251-block Memory Card */
#define VGCM_CARD_MAX_FILENAME   32u
#define VGCM_OS_BUS_CLOCK_HZ     162000000ull
#define VGCM_OS_CORE_CLOCK_HZ    486000000ull
#define VGCM_OS_TIMER_CLOCK_HZ   40500000ull  /* Bus clock / 4 */

typedef enum VgcmResult {
    VGCM_OK                 =  0,
    VGCM_ERR_INVALID_ARG    = -1,
    VGCM_ERR_NOT_INIT       = -2,
    VGCM_ERR_NO_MEM         = -3,
    VGCM_ERR_IO             = -4,
    VGCM_ERR_NOT_FOUND      = -5,
    VGCM_ERR_BAD_FORMAT     = -6,
    VGCM_ERR_OUT_OF_RANGE   = -7,
    VGCM_ERR_BUSY           = -8,
    VGCM_ERR_EXISTS         = -9,
    VGCM_ERR_NO_SPACE       = -10,
    VGCM_ERR_UNSUPPORTED    = -11,
} VgcmResult;

/* Big-endian read/write helpers for GameCube structures & guest memory */
static inline uint16_t vgcm_read_be16(const void *p) {
    const uint8_t *b = (const uint8_t *)p;
    return (uint16_t)(((uint16_t)b[0] << 8) | (uint16_t)b[1]);
}

static inline uint32_t vgcm_read_be32(const void *p) {
    const uint8_t *b = (const uint8_t *)p;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8)  | (uint32_t)b[3];
}

static inline uint64_t vgcm_read_be64(const void *p) {
    const uint8_t *b = (const uint8_t *)p;
    return ((uint64_t)vgcm_read_be32(b) << 32) | (uint64_t)vgcm_read_be32(b + 4);
}

static inline void vgcm_write_be16(void *p, uint16_t v) {
    uint8_t *b = (uint8_t *)p;
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)(v & 0xFFu);
}

static inline void vgcm_write_be32(void *p, uint32_t v) {
    uint8_t *b = (uint8_t *)p;
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)((v >> 16) & 0xFFu);
    b[2] = (uint8_t)((v >> 8) & 0xFFu);
    b[3] = (uint8_t)(v & 0xFFu);
}

static inline void vgcm_write_be64(void *p, uint64_t v) {
    uint8_t *b = (uint8_t *)p;
    vgcm_write_be32(b, (uint32_t)(v >> 32));
    vgcm_write_be32(b + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

#ifdef __cplusplus
}
#endif

#endif /* VITAGCM_TYPES_H */

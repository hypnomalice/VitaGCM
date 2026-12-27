/* SPDX-License-Identifier: MIT */
#ifndef VITAGCM_CARD_H
#define VITAGCM_CARD_H

#include "vitagcm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VgcmCardStat {
    char     filename[VGCM_CARD_MAX_FILENAME + 1];
    char     game_code[5];
    char     company_code[3];
    uint32_t length;
    uint32_t time_sec;
    uint32_t icon_addr;
    uint8_t  banner_fmt;
    uint16_t icon_fmt;
    uint16_t icon_speed;
    uint8_t  permissions;
    uint8_t  copy_times;
} VgcmCardStat;

typedef struct VgcmCard VgcmCard;

/** Mount a virtual GameCube Memory Card backed by `save_dir` (e.g. `ux0:data/GAME/saves`). */
VgcmCard *vgcm_card_mount(const char *save_dir, const char *game_code4, const char *company2,
                          VgcmResult *out_err);

/** Unmount the virtual Memory Card. */
void vgcm_card_unmount(VgcmCard *card);

/** Create a new save file of `length` bytes (zero-filled, atomic write). */
VgcmResult vgcm_card_create(VgcmCard *card, const char *filename, uint32_t length);

/** Query metadata for an existing save file (`CARDGetStatus`). */
VgcmResult vgcm_card_stat(VgcmCard *card, const char *filename, VgcmCardStat *out_stat);

/** Read `length` bytes from `offset` in a save file (`CARDRead`). */
VgcmResult vgcm_card_read(VgcmCard *card, const char *filename, void *dst,
                          uint32_t length, uint32_t offset);

/** Atomically write `length` bytes at `offset` in a save file (`CARDWrite`). */
VgcmResult vgcm_card_write(VgcmCard *card, const char *filename, const void *src,
                           uint32_t length, uint32_t offset);

/** Delete or rename a save file (`CARDDelete` / `CARDRename`). */
VgcmResult vgcm_card_delete(VgcmCard *card, const char *filename);
VgcmResult vgcm_card_rename(VgcmCard *card, const char *old_name, const char *new_name);

/** Compute remaining free blocks (out of `VGCM_CARD_MAX_BLOCKS`) and free file slots. */
VgcmResult vgcm_card_free_space(VgcmCard *card, uint32_t *out_free_bytes, uint32_t *out_free_files);

#ifdef __cplusplus
}
#endif

#endif /* VITAGCM_CARD_H */

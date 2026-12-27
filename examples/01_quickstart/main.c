/* SPDX-License-Identifier: MIT */
/* VitaGCM quickstart example: mount a GameCube ISO, read a file into MEM1, DMA to ARAM, save to CARD. */
#include <vitagcm/vitagcm.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    VgcmMemConfig mcfg = {0};
    VgcmMem *mem = vgcm_mem_create(&mcfg);
    if (!mem) return 1;

    VgcmResult err = VGCM_OK;
    VgcmDvd *dvd = vgcm_dvd_mount_iso("ux0:data/GAME/game.iso", &err);
    if (dvd) {
        const VgcmDiscHeader *hdr = vgcm_dvd_get_header(dvd);
        printf("Mounted %s (%s), FST entries=%u\n",
               hdr->game_name, hdr->game_id, vgcm_dvd_entry_count(dvd));
        VgcmDvdFile f;
        if (vgcm_dvd_open(dvd, "/opening.bnr", &f) == VGCM_OK) {
            uint32_t dst_addr = vgcm_arena_alloc(mem, f.length, 32);
            void *dst = vgcm_mem1_ptr(mem, dst_addr, f.length);
            if (dst && vgcm_dvd_read_sync(&f, dst, f.length, 0) > 0) {
                uint32_t ar = vgcm_ar_alloc(mem, f.length);
                if (ar != UINT32_MAX) {
                    vgcm_ar_dma(mem, VGCM_AR_MRAM_TO_ARAM, dst_addr, ar, f.length);
                }
            }
            vgcm_dvd_close(&f);
        }
        vgcm_dvd_unmount(dvd);
    }

    VgcmCard *card = vgcm_card_mount("ux0:data/GAME/saves", "GEZE", "8P", &err);
    if (card) {
        const char msg[] = "VITAGCM_SAVE_OK";
        vgcm_card_create(card, "slot0.sav", VGCM_CARD_SECTOR_SIZE);
        vgcm_card_write(card, "slot0.sav", msg, (uint32_t)sizeof(msg), 0);
        vgcm_card_unmount(card);
    }

    vgcm_mem_destroy(mem);
    return 0;
}

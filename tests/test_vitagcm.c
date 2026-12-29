/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#undef NDEBUG
#include <vitagcm/vitagcm.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static volatile int g_async_cb_bytes = -1;

static void on_async_read(int32_t bytes_read, VgcmDvdFile *file, void *user) {
    (void)file;
    int *flag = (int *)user;
    g_async_cb_bytes = bytes_read;
    *flag = 1;
}

static void write_synthetic_gcm(const char *path) {
    /* Layout:
     * 0x0000..0x0440: GameCube disc header
     * 0x0800..0x0900: FST (4 entries: root, /data dir, /data/hello.txt, /readme.bin)
     * 0x1000..0x1020: /data/hello.txt ("HELLO_VITAGCM_ISO!")
     * 0x1100..0x1200: /readme.bin (256-byte ramp)
     */
    uint8_t img[0x1400];
    memset(img, 0, sizeof(img));

    memcpy(img + 0x00, "GEZE8P", 6);
    img[0x06] = 0;
    img[0x07] = 0;
    vgcm_write_be32(img + 0x1C, VGCM_DISC_MAGIC_GC);
    memcpy(img + 0x20, "Billy Hatcher Test Disc", 23);
    vgcm_write_be32(img + 0x420, 0x0500u); /* DOL offset */
    vgcm_write_be32(img + 0x424, 0x0800u); /* FST offset */

    const char *str_data = "data";
    const char *str_hello = "hello.txt";
    const char *str_readme = "readme.bin";
    uint32_t off_data = 0;
    uint32_t off_hello = (uint32_t)strlen(str_data) + 1u;
    uint32_t off_readme = off_hello + (uint32_t)strlen(str_hello) + 1u;
    uint32_t str_total = off_readme + (uint32_t)strlen(str_readme) + 1u;
    uint32_t fst_size = 4u * 12u + str_total;
    vgcm_write_be32(img + 0x428, fst_size);
    vgcm_write_be32(img + 0x42C, fst_size);

    uint8_t *fst = img + 0x0800;
    /* Entry 0: root dir, count=4 */
    fst[0] = 1;
    vgcm_write_be32(fst + 8, 4u);
    /* Entry 1: /data dir, next=3 */
    fst[12 + 0] = 1;
    fst[12 + 1] = (uint8_t)(off_data >> 16);
    fst[12 + 2] = (uint8_t)(off_data >> 8);
    fst[12 + 3] = (uint8_t)(off_data & 0xFFu);
    vgcm_write_be32(fst + 12 + 4, 0u);
    vgcm_write_be32(fst + 12 + 8, 3u);
    /* Entry 2: /data/hello.txt */
    fst[24 + 0] = 0;
    fst[24 + 1] = (uint8_t)(off_hello >> 16);
    fst[24 + 2] = (uint8_t)(off_hello >> 8);
    fst[24 + 3] = (uint8_t)(off_hello & 0xFFu);
    vgcm_write_be32(fst + 24 + 4, 0x1000u);
    vgcm_write_be32(fst + 24 + 8, 18u);
    /* Entry 3: /readme.bin */
    fst[36 + 0] = 0;
    fst[36 + 1] = (uint8_t)(off_readme >> 16);
    fst[36 + 2] = (uint8_t)(off_readme >> 8);
    fst[36 + 3] = (uint8_t)(off_readme & 0xFFu);
    vgcm_write_be32(fst + 36 + 4, 0x1100u);
    vgcm_write_be32(fst + 36 + 8, 256u);

    char *st = (char *)(fst + 48);
    strcpy(st + off_data, str_data);
    strcpy(st + off_hello, str_hello);
    strcpy(st + off_readme, str_readme);

    memcpy(img + 0x1000, "HELLO_VITAGCM_ISO!", 18);
    for (int i = 0; i < 256; i++) img[0x1100 + i] = (uint8_t)i;

    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    assert(fwrite(img, 1, sizeof(img), fp) == sizeof(img));
    fclose(fp);
}

static void write_synthetic_wii(const char *path) {
    /* Synthetic Wii partition layout verifying << 2 offset scaling:
     * 0x0018: VGCM_DISC_MAGIC_WII
     * 0x0420: DOL offset >> 2 (0x0500 >> 2)
     * 0x0424: FST offset >> 2 (0x0800 >> 2)
     * 0x0428: FST size   >> 2 (aligned up to 4 bytes)
     * 0x1000: /wii.txt ("WII_SHIFT2_OK!")
     */
    uint8_t img[0x1200];
    memset(img, 0, sizeof(img));

    memcpy(img + 0x00, "RMGE01", 6);
    vgcm_write_be32(img + 0x18, VGCM_DISC_MAGIC_WII);
    memcpy(img + 0x20, "Synthetic Wii Test Disc", 23);

    const char *fname = "wii.txt";
    uint32_t fst_bytes = (2u * 12u + (uint32_t)strlen(fname) + 1u + 3u) & ~3u;
    vgcm_write_be32(img + 0x420, 0x0500u >> 2);
    vgcm_write_be32(img + 0x424, 0x0800u >> 2);
    vgcm_write_be32(img + 0x428, fst_bytes >> 2);
    vgcm_write_be32(img + 0x42C, fst_bytes >> 2);

    uint8_t *fst = img + 0x0800;
    fst[0] = 1;
    vgcm_write_be32(fst + 8, 2u);
    fst[12 + 0] = 0;
    vgcm_write_be32(fst + 12 + 4, 0x1000u >> 2); /* scaled >> 2 */
    vgcm_write_be32(fst + 12 + 8, 14u);
    strcpy((char *)(fst + 24), fname);
    memcpy(img + 0x1000, "WII_SHIFT2_OK!", 14);

    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    assert(fwrite(img, 1, sizeof(img), fp) == sizeof(img));
    fclose(fp);
}

int main(void) {
    /* 1. OS clock, overflow-safe conversions & mutex */
    uint64_t t0 = vgcm_os_get_time();
    vgcm_os_sleep_us(2000u);
    uint64_t t1 = vgcm_os_get_time();
    assert(t1 > t0);
    assert(vgcm_os_ticks_to_usec(t1 - t0) >= 1000ull);
    /* Verify large tick/usec conversions do not overflow 64-bit intermediate products */
    uint64_t big_us = 1000000000000ull; /* ~11.5 days */
    assert(vgcm_os_ticks_to_usec(vgcm_os_usec_to_ticks(big_us)) == big_us);

    VgcmMutex *mtx = vgcm_mutex_create("test");
    assert(mtx != NULL);
    vgcm_mutex_lock(mtx);
    vgcm_mutex_unlock(mtx);
    vgcm_mutex_destroy(mtx);

    /* 2. MEM1 / ARAM + DMA + Arena */
    VgcmMemConfig mcfg = { .mem1_size = 2u * 1024u * 1024u, .aram_size = 1u * 1024u * 1024u, .arena_lo_start = 0x10000u };
    VgcmMem *mem = vgcm_mem_create(&mcfg);
    assert(mem != NULL);
    uint32_t gaddr = vgcm_arena_alloc(mem, 1024u, 32u);
    assert((gaddr & 0x80000000u) != 0u && (gaddr & 31u) == 0u);
    uint8_t *p_cached   = (uint8_t *)vgcm_mem1_ptr(mem, gaddr, 1024u);
    uint8_t *p_uncached = (uint8_t *)vgcm_mem1_ptr(mem, (gaddr - 0x80000000u) + 0xC0000000u, 1024u);
    assert(p_cached != NULL && p_cached == p_uncached);
    for (int i = 0; i < 1024; i++) p_cached[i] = (uint8_t)(i * 7 + 3);

    uint32_t ar = vgcm_ar_alloc(mem, 1024u);
    assert(ar == 0u);
    assert(vgcm_ar_dma(mem, VGCM_AR_MRAM_TO_ARAM, gaddr, ar, 1024u) == VGCM_OK);
    memset(p_cached, 0, 1024u);
    assert(vgcm_ar_dma(mem, VGCM_AR_ARAM_TO_MRAM, gaddr, ar, 1024u) == VGCM_OK);
    for (int i = 0; i < 1024; i++) assert(p_cached[i] == (uint8_t)(i * 7 + 3));

    VgcmMemStats ms;
    vgcm_mem_get_stats(mem, &ms);
    assert(ms.ar_dma_count == 2u && ms.ar_dma_bytes == 2048u);
    /* 32-bit align wrap guards */
    assert(vgcm_ar_alloc(mem, UINT32_MAX - 8u) == UINT32_MAX);
    assert(vgcm_arena_alloc(mem, UINT32_MAX - 8u, 32u) == 0u);
    vgcm_mem_destroy(mem);

    /* 3. DVD ISO mount + sync & async reads */
    const char *iso_path = "/tmp/test_vitagcm.gcm";
    write_synthetic_gcm(iso_path);
    VgcmResult err = VGCM_OK;
    VgcmDvd *dvd = vgcm_dvd_mount_iso(iso_path, &err);
    assert(dvd != NULL && err == VGCM_OK);
    assert(strcmp(vgcm_dvd_get_header(dvd)->game_id, "GEZE8P") == 0);
    assert(vgcm_dvd_entry_count(dvd) == 4u);

    int32_t e_hello = vgcm_dvd_convert_path_to_entrynum(dvd, "DATA/HELLO.TXT");
    assert(e_hello == 2);
    VgcmDvdFile fh;
    assert(vgcm_dvd_fast_open(dvd, e_hello, &fh) == VGCM_OK);
    char txt[32] = {0};
    assert(vgcm_dvd_read_sync(&fh, txt, 18u, 0u) == 18);
    assert(strcmp(txt, "HELLO_VITAGCM_ISO!") == 0);

    VgcmDvdFile fr;
    assert(vgcm_dvd_open(dvd, "/readme.bin", &fr) == VGCM_OK);
    uint8_t ramp[256] = {0};
    int done_flag = 0;
    VgcmDvdAsyncReq *req = vgcm_dvd_read_async(&fr, ramp, 256u, 0u, on_async_read, &done_flag);
    assert(req != NULL);
    assert(vgcm_dvd_req_wait(req) == 256);
    assert(vgcm_dvd_req_status(req) == VGCM_DVD_STATE_DONE);
    assert(done_flag == 1 && g_async_cb_bytes == 256);
    for (int i = 0; i < 256; i++) assert(ramp[i] == (uint8_t)i);
    vgcm_dvd_req_free(req);
    vgcm_dvd_unmount(dvd);
    remove(iso_path);

    /* 3b. Synthetic Wii ISO << 2 offset scaling */
    const char *wii_path = "/tmp/test_vitagcm_wii.iso";
    write_synthetic_wii(wii_path);
    VgcmDvd *wdvd = vgcm_dvd_mount_iso(wii_path, &err);
    assert(wdvd != NULL && err == VGCM_OK);
    assert(vgcm_dvd_get_header(wdvd)->magic == VGCM_DISC_MAGIC_WII);
    VgcmDvdFile wfh;
    assert(vgcm_dvd_open(wdvd, "/WII.TXT", &wfh) == VGCM_OK);
    char wtxt[32] = {0};
    assert(vgcm_dvd_read_sync(&wfh, wtxt, 14u, 0u) == 14);
    assert(strcmp(wtxt, "WII_SHIFT2_OK!") == 0);
    vgcm_dvd_close(&wfh);
    vgcm_dvd_unmount(wdvd);
    remove(wii_path);

    /* 4. DVD extracted directory mount (exercises persistent FD + close + async after close) */
    mkdir("/tmp/test_vitagcm_dir", 0755);
    mkdir("/tmp/test_vitagcm_dir/sub", 0755);
    FILE *df = fopen("/tmp/test_vitagcm_dir/sub/test.dat", "wb");
    assert(df != NULL);
    fwrite("DIR_MODE_OK", 1, 11, df);
    fclose(df);

    VgcmDvd *ddvd = vgcm_dvd_mount_dir("/tmp/test_vitagcm_dir", &err);
    assert(ddvd != NULL && err == VGCM_OK);
    VgcmDvdFile dfh;
    assert(vgcm_dvd_open(ddvd, "sub/TEST.DAT", &dfh) == VGCM_OK);
    char dbuf[16] = {0};
    assert(vgcm_dvd_read_sync(&dfh, dbuf, 11u, 0u) == 11);
    assert(strcmp(dbuf, "DIR_MODE_OK") == 0);
    char abuf[16] = {0};
    VgcmDvdAsyncReq *dreq = vgcm_dvd_read_async(&dfh, abuf, 11u, 0u, NULL, NULL);
    assert(dreq != NULL);
    vgcm_dvd_close(&dfh);
    assert(vgcm_dvd_req_wait(dreq) == 11);
    assert(strcmp(abuf, "DIR_MODE_OK") == 0);
    vgcm_dvd_req_free(dreq);
    vgcm_dvd_unmount(ddvd);
    remove("/tmp/test_vitagcm_dir/sub/test.dat");

    /* 5. Virtual Memory Card (CARD) */
    VgcmCard *card = vgcm_card_mount("/tmp/test_vitagcm_card", "GEZE", "8P", &err);
    assert(card != NULL && err == VGCM_OK);
    vgcm_card_delete(card, "save0");
    vgcm_card_delete(card, "save1");
    /* Enforce VGCM_CARD_MAX_BLOCKS limit */
    assert(vgcm_card_create(card, "too_big", (VGCM_CARD_MAX_BLOCKS + 1u) * VGCM_CARD_SECTOR_SIZE) == VGCM_ERR_NO_SPACE);
    assert(vgcm_card_create(card, "save0", VGCM_CARD_SECTOR_SIZE) == VGCM_OK);
    const char payload[] = "BILLY_HATCHER_SAVE_DATA_V1";
    assert(vgcm_card_write(card, "save0", payload, (uint32_t)sizeof(payload), 16u) == VGCM_OK);
    char rback[64] = {0};
    assert(vgcm_card_read(card, "save0", rback, (uint32_t)sizeof(payload), 16u) == VGCM_OK);
    assert(strcmp(rback, payload) == 0);
    VgcmCardStat cst;
    assert(vgcm_card_stat(card, "save0", &cst) == VGCM_OK);
    assert(strcmp(cst.game_code, "GEZE") == 0 && cst.length == VGCM_CARD_SECTOR_SIZE);
    assert(vgcm_card_rename(card, "save0", "save1") == VGCM_OK);
    assert(vgcm_card_stat(card, "save1", &cst) == VGCM_OK);
    uint32_t fbytes = 0, ffiles = 0;
    assert(vgcm_card_free_space(card, &fbytes, &ffiles) == VGCM_OK);
    assert(fbytes == (VGCM_CARD_MAX_BLOCKS - 1u) * VGCM_CARD_SECTOR_SIZE);
    assert(vgcm_card_delete(card, "save1") == VGCM_OK);
    /* Corrupt .gci header claiming bogus huge length must be rejected safely before malloc */
    FILE *bad_gci = fopen("/tmp/test_vitagcm_card/corrupt.gci", "wb");
    assert(bad_gci != NULL);
    uint8_t bad_hdr[64];
    memset(bad_hdr, 0, sizeof(bad_hdr));
    vgcm_write_be32(bad_hdr + 0x3C, 0x7FFFFFFFu);
    assert(fwrite(bad_hdr, 1, sizeof(bad_hdr), bad_gci) == sizeof(bad_hdr));
    fclose(bad_gci);
    assert(vgcm_card_read(card, "corrupt", rback, 4u, 0u) == VGCM_ERR_BAD_FORMAT);
    assert(vgcm_card_write(card, "corrupt", payload, 4u, 0u) == VGCM_ERR_BAD_FORMAT);
    assert(vgcm_card_delete(card, "corrupt") == VGCM_OK);
    vgcm_card_unmount(card);

    printf("[PASS] test_vitagcm (OS clock/mutex, MEM1/ARAM DMA, ISO+Dir DVD sync/async, CARD atomic saves)\n");
    return 0;
}

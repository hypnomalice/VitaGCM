/* SPDX-License-Identifier: MIT */
#if defined(VITAGCM_HOST_ONLY) || !defined(__vita__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <vitagcm/vitagcm_card.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* 64-byte GCI-compatible file header stored ahead of payload bytes */
#define GCI_HEADER_SIZE 64u

struct VgcmCard {
    char save_dir[384];
    char game_code[5];
    char company_code[3];
};

static bool ensure_dir_exists(const char *path) {
    char tmp[384];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    if (len == 0) return false;
    if (tmp[len - 1] == '/' || tmp[len - 1] == '\\') tmp[len - 1] = '\0';

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
            if (p[-1] != ':') sceIoMkdir(tmp, 0777);
#else
            mkdir(tmp, 0755);
#endif
            *p = saved;
        }
    }
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    sceIoMkdir(tmp, 0777);
    SceIoStat st;
    return sceIoGetstat(tmp, &st) >= 0;
#else
    mkdir(tmp, 0755);
    struct stat st;
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static bool sanitize_filename(const char *name, char *out, size_t out_sz) {
    if (!name || !name[0]) return false;
    size_t w = 0;
    for (const char *p = name; *p && w + 1 < out_sz && w < VGCM_CARD_MAX_FILENAME; p++) {
        char c = *p;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            c = '_';
        }
        out[w++] = c;
    }
    if (w == 0) return false;
    out[w] = '\0';
    if (strcmp(out, ".") == 0 || strcmp(out, "..") == 0) return false;
    return true;
}

static bool build_gci_path(const VgcmCard *card, const char *filename, char *out, size_t out_sz) {
    char clean[VGCM_CARD_MAX_FILENAME + 1];
    if (!sanitize_filename(filename, clean, sizeof(clean))) return false;
    int n = snprintf(out, out_sz, "%s/%s.gci", card->save_dir, clean);
    return n > 0 && (size_t)n < out_sz;
}

static void encode_gci_header(uint8_t hdr[GCI_HEADER_SIZE], const VgcmCardStat *st) {
    memset(hdr, 0, GCI_HEADER_SIZE);
    memcpy(hdr + 0x00, st->game_code, 4);
    memcpy(hdr + 0x04, st->company_code, 2);
    hdr[0x07] = st->banner_fmt;
    size_t fl = strlen(st->filename);
    if (fl > VGCM_CARD_MAX_FILENAME) fl = VGCM_CARD_MAX_FILENAME;
    memcpy(hdr + 0x08, st->filename, fl);
    vgcm_write_be32(hdr + 0x28, st->time_sec);
    vgcm_write_be32(hdr + 0x2C, st->icon_addr);
    vgcm_write_be16(hdr + 0x30, st->icon_fmt);
    vgcm_write_be16(hdr + 0x32, st->icon_speed);
    hdr[0x34] = st->permissions;
    hdr[0x35] = st->copy_times;
    uint16_t blocks = (uint16_t)((st->length + VGCM_CARD_SECTOR_SIZE - 1u) / VGCM_CARD_SECTOR_SIZE);
    vgcm_write_be16(hdr + 0x38, blocks);
    vgcm_write_be32(hdr + 0x3C, st->length);
}

static void decode_gci_header(const uint8_t hdr[GCI_HEADER_SIZE], VgcmCardStat *st) {
    memset(st, 0, sizeof(*st));
    memcpy(st->game_code, hdr + 0x00, 4);
    st->game_code[4] = '\0';
    memcpy(st->company_code, hdr + 0x04, 2);
    st->company_code[2] = '\0';
    st->banner_fmt = hdr[0x07];
    memcpy(st->filename, hdr + 0x08, VGCM_CARD_MAX_FILENAME);
    st->filename[VGCM_CARD_MAX_FILENAME] = '\0';
    st->time_sec = vgcm_read_be32(hdr + 0x28);
    st->icon_addr = vgcm_read_be32(hdr + 0x2C);
    st->icon_fmt = vgcm_read_be16(hdr + 0x30);
    st->icon_speed = vgcm_read_be16(hdr + 0x32);
    st->permissions = hdr[0x34];
    st->copy_times = hdr[0x35];
    st->length = vgcm_read_be32(hdr + 0x3C);
}

static VgcmResult atomic_write_file(const char *path, const uint8_t *hdr, const uint8_t *payload, uint32_t len) {
    char tmp_path[520];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return VGCM_ERR_IO;
    bool ok = (fwrite(hdr, 1, GCI_HEADER_SIZE, fp) == GCI_HEADER_SIZE);
    if (ok && len > 0) ok = (fwrite(payload, 1, len, fp) == len);
    if (fflush(fp) != 0) ok = false;
    fclose(fp);
    if (!ok) {
        remove(tmp_path);
        return VGCM_ERR_IO;
    }
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    sceIoRemove(path);
    if (sceIoRename(tmp_path, path) < 0) {
        sceIoRemove(tmp_path);
        return VGCM_ERR_IO;
    }
#else
    if (rename(tmp_path, path) != 0) {
        remove(tmp_path);
        return VGCM_ERR_IO;
    }
#endif
    return VGCM_OK;
}

VgcmCard *vgcm_card_mount(const char *save_dir, const char *game_code4, const char *company2,
                          VgcmResult *out_err) {
    if (out_err) *out_err = VGCM_OK;
    if (!save_dir || !save_dir[0]) {
        if (out_err) *out_err = VGCM_ERR_INVALID_ARG;
        return NULL;
    }
    if (!ensure_dir_exists(save_dir)) {
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }
    VgcmCard *c = (VgcmCard *)calloc(1, sizeof(VgcmCard));
    if (!c) {
        if (out_err) *out_err = VGCM_ERR_NO_MEM;
        return NULL;
    }
    snprintf(c->save_dir, sizeof(c->save_dir), "%s", save_dir);
    snprintf(c->game_code, sizeof(c->game_code), "%.4s", game_code4 ? game_code4 : "GCM0");
    snprintf(c->company_code, sizeof(c->company_code), "%.2s", company2 ? company2 : "00");
    return c;
}

void vgcm_card_unmount(VgcmCard *card) {
    free(card);
}

VgcmResult vgcm_card_create(VgcmCard *card, const char *filename, uint32_t length) {
    if (!card || !filename || length == 0u) return VGCM_ERR_INVALID_ARG;
    char path[512];
    if (!build_gci_path(card, filename, path, sizeof(path))) return VGCM_ERR_INVALID_ARG;

    FILE *check = fopen(path, "rb");
    if (check) {
        fclose(check);
        return VGCM_ERR_EXISTS;
    }

    VgcmCardStat st;
    memset(&st, 0, sizeof(st));
    snprintf(st.filename, sizeof(st.filename), "%.32s", filename);
    snprintf(st.game_code, sizeof(st.game_code), "%.4s", card->game_code);
    snprintf(st.company_code, sizeof(st.company_code), "%.2s", card->company_code);
    st.length = length;
    st.time_sec = (uint32_t)time(NULL);
    st.permissions = 0x04u; /* Public read/write */

    uint8_t hdr[GCI_HEADER_SIZE];
    encode_gci_header(hdr, &st);
    uint8_t *zeros = (uint8_t *)calloc(1, length);
    if (!zeros) return VGCM_ERR_NO_MEM;
    VgcmResult res = atomic_write_file(path, hdr, zeros, length);
    free(zeros);
    return res;
}

VgcmResult vgcm_card_stat(VgcmCard *card, const char *filename, VgcmCardStat *out_stat) {
    if (!card || !filename || !out_stat) return VGCM_ERR_INVALID_ARG;
    char path[512];
    if (!build_gci_path(card, filename, path, sizeof(path))) return VGCM_ERR_INVALID_ARG;

    FILE *fp = fopen(path, "rb");
    if (!fp) return VGCM_ERR_NOT_FOUND;
    uint8_t hdr[GCI_HEADER_SIZE];
    size_t got = fread(hdr, 1, GCI_HEADER_SIZE, fp);
    fclose(fp);
    if (got != GCI_HEADER_SIZE) return VGCM_ERR_BAD_FORMAT;
    decode_gci_header(hdr, out_stat);
    return VGCM_OK;
}

VgcmResult vgcm_card_read(VgcmCard *card, const char *filename, void *dst,
                          uint32_t length, uint32_t offset) {
    if (!card || !filename || !dst) return VGCM_ERR_INVALID_ARG;
    char path[512];
    if (!build_gci_path(card, filename, path, sizeof(path))) return VGCM_ERR_INVALID_ARG;

    FILE *fp = fopen(path, "rb");
    if (!fp) return VGCM_ERR_NOT_FOUND;
    uint8_t hdr[GCI_HEADER_SIZE];
    if (fread(hdr, 1, GCI_HEADER_SIZE, fp) != GCI_HEADER_SIZE) {
        fclose(fp);
        return VGCM_ERR_BAD_FORMAT;
    }
    VgcmCardStat st;
    decode_gci_header(hdr, &st);
    if (offset > st.length || length > st.length - offset) {
        fclose(fp);
        return VGCM_ERR_OUT_OF_RANGE;
    }
    if (fseek(fp, (long)(GCI_HEADER_SIZE + offset), SEEK_SET) != 0 ||
        fread(dst, 1, length, fp) != length) {
        fclose(fp);
        return VGCM_ERR_IO;
    }
    fclose(fp);
    return VGCM_OK;
}

VgcmResult vgcm_card_write(VgcmCard *card, const char *filename, const void *src,
                           uint32_t length, uint32_t offset) {
    if (!card || !filename || !src) return VGCM_ERR_INVALID_ARG;
    char path[512];
    if (!build_gci_path(card, filename, path, sizeof(path))) return VGCM_ERR_INVALID_ARG;

    FILE *fp = fopen(path, "rb");
    if (!fp) return VGCM_ERR_NOT_FOUND;
    uint8_t hdr[GCI_HEADER_SIZE];
    if (fread(hdr, 1, GCI_HEADER_SIZE, fp) != GCI_HEADER_SIZE) {
        fclose(fp);
        return VGCM_ERR_BAD_FORMAT;
    }
    VgcmCardStat st;
    decode_gci_header(hdr, &st);
    if (offset > st.length || length > st.length - offset) {
        fclose(fp);
        return VGCM_ERR_OUT_OF_RANGE;
    }
    uint8_t *buf = (uint8_t *)malloc(st.length);
    if (!buf) {
        fclose(fp);
        return VGCM_ERR_NO_MEM;
    }
    if (fread(buf, 1, st.length, fp) != st.length) {
        free(buf);
        fclose(fp);
        return VGCM_ERR_IO;
    }
    fclose(fp);

    memcpy(buf + offset, src, length);
    st.time_sec = (uint32_t)time(NULL);
    encode_gci_header(hdr, &st);
    VgcmResult res = atomic_write_file(path, hdr, buf, st.length);
    free(buf);
    return res;
}

VgcmResult vgcm_card_delete(VgcmCard *card, const char *filename) {
    if (!card || !filename) return VGCM_ERR_INVALID_ARG;
    char path[512];
    if (!build_gci_path(card, filename, path, sizeof(path))) return VGCM_ERR_INVALID_ARG;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    return (sceIoRemove(path) >= 0) ? VGCM_OK : VGCM_ERR_NOT_FOUND;
#else
    return (remove(path) == 0) ? VGCM_OK : VGCM_ERR_NOT_FOUND;
#endif
}

VgcmResult vgcm_card_rename(VgcmCard *card, const char *old_name, const char *new_name) {
    if (!card || !old_name || !new_name) return VGCM_ERR_INVALID_ARG;
    char old_path[512], new_path[512];
    if (!build_gci_path(card, old_name, old_path, sizeof(old_path)) ||
        !build_gci_path(card, new_name, new_path, sizeof(new_path))) {
        return VGCM_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(old_path, "rb");
    if (!fp) return VGCM_ERR_NOT_FOUND;
    uint8_t hdr[GCI_HEADER_SIZE];
    if (fread(hdr, 1, GCI_HEADER_SIZE, fp) != GCI_HEADER_SIZE) {
        fclose(fp);
        return VGCM_ERR_BAD_FORMAT;
    }
    VgcmCardStat st;
    decode_gci_header(hdr, &st);
    uint8_t *buf = (uint8_t *)malloc(st.length ? st.length : 1u);
    if (!buf) {
        fclose(fp);
        return VGCM_ERR_NO_MEM;
    }
    if (st.length > 0 && fread(buf, 1, st.length, fp) != st.length) {
        free(buf);
        fclose(fp);
        return VGCM_ERR_IO;
    }
    fclose(fp);

    snprintf(st.filename, sizeof(st.filename), "%.32s", new_name);
    st.time_sec = (uint32_t)time(NULL);
    encode_gci_header(hdr, &st);
    VgcmResult res = atomic_write_file(new_path, hdr, buf, st.length);
    free(buf);
    if (res == VGCM_OK && strcmp(old_path, new_path) != 0) {
        remove(old_path);
    }
    return res;
}

VgcmResult vgcm_card_free_space(VgcmCard *card, uint32_t *out_free_bytes, uint32_t *out_free_files) {
    if (!card) return VGCM_ERR_INVALID_ARG;
    uint32_t used_blocks = 0;
    uint32_t used_files = 0;

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID dfd = sceIoDopen(card->save_dir);
    if (dfd >= 0) {
        SceIoDirent ent;
        memset(&ent, 0, sizeof(ent));
        while (sceIoDread(dfd, &ent) > 0) {
            size_t nl = strlen(ent.d_name);
            if (nl > 4 && strcmp(ent.d_name + nl - 4, ".gci") == 0) {
                used_files++;
                uint32_t payload = ent.d_stat.st_size > GCI_HEADER_SIZE ? (uint32_t)(ent.d_stat.st_size - GCI_HEADER_SIZE) : 0u;
                used_blocks += (payload + VGCM_CARD_SECTOR_SIZE - 1u) / VGCM_CARD_SECTOR_SIZE;
            }
            memset(&ent, 0, sizeof(ent));
        }
        sceIoDclose(dfd);
    }
#else
    DIR *dp = opendir(card->save_dir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            size_t nl = strlen(de->d_name);
            if (nl > 4 && strcmp(de->d_name + nl - 4, ".gci") == 0) {
                char full[768];
                snprintf(full, sizeof(full), "%s/%s", card->save_dir, de->d_name);
                struct stat st;
                if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
                    used_files++;
                    uint32_t payload = (uint32_t)st.st_size > GCI_HEADER_SIZE ? (uint32_t)st.st_size - GCI_HEADER_SIZE : 0u;
                    used_blocks += (payload + VGCM_CARD_SECTOR_SIZE - 1u) / VGCM_CARD_SECTOR_SIZE;
                }
            }
        }
        closedir(dp);
    }
#endif

    uint32_t free_blocks = (used_blocks < VGCM_CARD_MAX_BLOCKS) ? (VGCM_CARD_MAX_BLOCKS - used_blocks) : 0u;
    if (out_free_bytes) *out_free_bytes = free_blocks * VGCM_CARD_SECTOR_SIZE;
    if (out_free_files) *out_free_files = (used_files < 127u) ? (127u - used_files) : 0u;
    return VGCM_OK;
}

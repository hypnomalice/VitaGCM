/* SPDX-License-Identifier: MIT */
#if defined(VITAGCM_HOST_ONLY) || !defined(__vita__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <vitagcm/vitagcm_dvd.h>
#include <vitagcm/vitagcm_os.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#endif

typedef struct DvdFstNode {
    bool     is_dir;
    uint32_t offset;
    uint32_t length;
    char     path[256];
    char     host_path[512];
} DvdFstNode;

struct VgcmDvdAsyncReq {
    VgcmDvdFile      file;
    void            *dst;
    uint32_t         length;
    uint32_t         offset;
    VgcmDvdCallback  cb;
    void            *user;
    volatile int32_t status;
    volatile int32_t result;
    struct VgcmDvdAsyncReq *next;
};

struct VgcmDvd {
    bool            is_iso;
    FILE           *iso_fp;
    uint64_t        iso_size;
    VgcmDiscHeader  header;
    DvdFstNode     *nodes;
    uint32_t        node_count;
    uint32_t        node_cap;
    VgcmMutex      *io_mtx;
    VgcmMutex      *q_mtx;
    VgcmThread     *worker;
    volatile bool   stop_worker;
    VgcmDvdAsyncReq *q_head;
    VgcmDvdAsyncReq *q_tail;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID          wake_sema;
#else
    pthread_mutex_t wake_mtx;
    pthread_cond_t  wake_cond;
    bool            wake_inited;
#endif
};

static int strcasecmp_ascii(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static void normalize_gc_path(const char *in, char *out, size_t out_sz) {
    if (!in || !out || out_sz < 2) return;
    size_t w = 0;
    out[w++] = '/';
    const char *p = in;
    while (*p == '/' || *p == '\\') p++;
    while (*p && w + 1 < out_sz) {
        char c = (*p == '\\') ? '/' : *p;
        if (c == '/' && w > 0 && out[w - 1] == '/') {
            p++;
            continue;
        }
        out[w++] = c;
        p++;
    }
    if (w > 1 && out[w - 1] == '/') w--;
    out[w] = '\0';
}

static bool dvd_push_node(VgcmDvd *dvd, const DvdFstNode *node) {
    if (dvd->node_count >= dvd->node_cap) {
        uint32_t ncap = dvd->node_cap ? dvd->node_cap * 2u : 64u;
        DvdFstNode *nn = (DvdFstNode *)realloc(dvd->nodes, (size_t)ncap * sizeof(DvdFstNode));
        if (!nn) return false;
        dvd->nodes = nn;
        dvd->node_cap = ncap;
    }
    dvd->nodes[dvd->node_count++] = *node;
    return true;
}

static void dvd_signal_worker(VgcmDvd *dvd) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (dvd->wake_sema >= 0) sceKernelSignalSema(dvd->wake_sema, 1);
#else
    if (dvd->wake_inited) {
        pthread_mutex_lock(&dvd->wake_mtx);
        pthread_cond_signal(&dvd->wake_cond);
        pthread_mutex_unlock(&dvd->wake_mtx);
    }
#endif
}

static void dvd_worker_loop(void *arg) {
    VgcmDvd *dvd = (VgcmDvd *)arg;
    for (;;) {
        vgcm_mutex_lock(dvd->q_mtx);
        VgcmDvdAsyncReq *req = dvd->q_head;
        if (req) {
            dvd->q_head = req->next;
            if (!dvd->q_head) dvd->q_tail = NULL;
            req->next = NULL;
        }
        bool stopping = dvd->stop_worker;
        vgcm_mutex_unlock(dvd->q_mtx);

        if (!req) {
            if (stopping) break;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
            sceKernelWaitSema(dvd->wake_sema, 1, NULL);
#else
            pthread_mutex_lock(&dvd->wake_mtx);
            if (!dvd->stop_worker && !dvd->q_head) {
                pthread_cond_wait(&dvd->wake_cond, &dvd->wake_mtx);
            }
            pthread_mutex_unlock(&dvd->wake_mtx);
#endif
            continue;
        }

        int32_t n = vgcm_dvd_read_sync(&req->file, req->dst, req->length, req->offset);
        req->result = n;
        req->status = (n >= 0) ? VGCM_DVD_STATE_DONE : VGCM_DVD_STATE_ERROR;
        if (req->cb) {
            req->cb(n, &req->file, req->user);
        }
    }
}

static bool dvd_start_worker(VgcmDvd *dvd) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    dvd->wake_sema = -1;
#endif
    dvd->io_mtx = vgcm_mutex_create("vgcm_dvd_io");
    dvd->q_mtx  = vgcm_mutex_create("vgcm_dvd_q");
    if (!dvd->io_mtx || !dvd->q_mtx) return false;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    dvd->wake_sema = sceKernelCreateSema("vgcm_dvd_wake", 0, 0, 1024, NULL);
    if (dvd->wake_sema < 0) return false;
#else
    pthread_mutex_init(&dvd->wake_mtx, NULL);
    pthread_cond_init(&dvd->wake_cond, NULL);
    dvd->wake_inited = true;
#endif
    dvd->stop_worker = false;
    dvd->worker = vgcm_thread_create("vgcm_dvd_thr", dvd_worker_loop, dvd, 65536u, 0);
    return dvd->worker != NULL;
}

static bool parse_iso_fst(VgcmDvd *dvd, const uint8_t *fst, uint32_t fst_size) {
    if (fst_size < 12u) return false;
    uint32_t num_entries = vgcm_read_be32(fst + 8);
    if (num_entries == 0u || num_entries > (fst_size / 12u)) return false;

    uint32_t str_table_off = num_entries * 12u;
    const char *str_table = (const char *)(fst + str_table_off);
    uint32_t str_table_len = fst_size - str_table_off;

    /* Stack of parent directory end indices and path lengths */
    uint32_t dir_end_stack[64];
    size_t   path_len_stack[64];
    int      sp = 0;
    char     cur_path[256];
    cur_path[0] = '\0';
    size_t   cur_len = 0;

    for (uint32_t i = 0; i < num_entries; i++) {
        while (sp > 0 && i >= dir_end_stack[sp - 1]) {
            sp--;
            cur_len = path_len_stack[sp];
            cur_path[cur_len] = '\0';
        }

        const uint8_t *ent = fst + i * 12u;
        uint8_t flags = ent[0];
        uint32_t name_off = ((uint32_t)ent[1] << 16) | ((uint32_t)ent[2] << 8) | (uint32_t)ent[3];
        uint32_t offset = vgcm_read_be32(ent + 4);
        uint32_t length = vgcm_read_be32(ent + 8);

        DvdFstNode node;
        memset(&node, 0, sizeof(node));
        node.is_dir = (flags != 0);
        node.offset = offset;
        node.length = length;

        if (i == 0) {
            strcpy(node.path, "/");
        } else {
            const char *name = (name_off < str_table_len) ? (str_table + name_off) : "";
            char raw_path[256];
            if (cur_len == 0) {
                snprintf(raw_path, sizeof(raw_path), "/%s", name);
            } else {
                snprintf(raw_path, sizeof(raw_path), "%s/%s", cur_path, name);
            }
            normalize_gc_path(raw_path, node.path, sizeof(node.path));

            if (node.is_dir && sp < 64) {
                dir_end_stack[sp] = length;
                path_len_stack[sp] = cur_len;
                sp++;
                size_t nl = strlen(node.path);
                if (nl >= sizeof(cur_path)) nl = sizeof(cur_path) - 1;
                memcpy(cur_path, node.path, nl);
                cur_path[nl] = '\0';
                cur_len = nl;
            }
        }

        if (!dvd_push_node(dvd, &node)) return false;
    }
    return true;
}

VgcmDvd *vgcm_dvd_mount_iso(const char *iso_path, VgcmResult *out_err) {
    if (out_err) *out_err = VGCM_OK;
    if (!iso_path || !iso_path[0]) {
        if (out_err) *out_err = VGCM_ERR_INVALID_ARG;
        return NULL;
    }

    FILE *fp = fopen(iso_path, "rb");
    if (!fp) {
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }
    long fsz = ftell(fp);
    if (fsz < (long)VGCM_DVD_HEADER_SIZE) {
        fclose(fp);
        if (out_err) *out_err = VGCM_ERR_BAD_FORMAT;
        return NULL;
    }
    rewind(fp);

    uint8_t hdr[VGCM_DVD_HEADER_SIZE];
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        fclose(fp);
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }

    uint32_t gc_magic  = vgcm_read_be32(hdr + 0x1C);
    uint32_t wii_magic = vgcm_read_be32(hdr + 0x18);
    if (gc_magic != VGCM_DISC_MAGIC_GC && wii_magic != VGCM_DISC_MAGIC_WII) {
        fclose(fp);
        if (out_err) *out_err = VGCM_ERR_BAD_FORMAT;
        return NULL;
    }

    VgcmDvd *dvd = (VgcmDvd *)calloc(1, sizeof(VgcmDvd));
    if (!dvd) {
        fclose(fp);
        if (out_err) *out_err = VGCM_ERR_NO_MEM;
        return NULL;
    }

    dvd->is_iso = true;
    dvd->iso_fp = fp;
    dvd->iso_size = (uint64_t)fsz;
    memcpy(dvd->header.game_id, hdr + 0x00, 6);
    dvd->header.game_id[6] = '\0';
    dvd->header.disc_number = hdr[0x06];
    dvd->header.disc_version = hdr[0x07];
    dvd->header.audio_streaming = hdr[0x08];
    dvd->header.stream_buf_size = hdr[0x09];
    dvd->header.magic = (gc_magic == VGCM_DISC_MAGIC_GC) ? gc_magic : wii_magic;
    memcpy(dvd->header.game_name, hdr + 0x20, 64);
    dvd->header.game_name[64] = '\0';
    dvd->header.dol_offset   = vgcm_read_be32(hdr + 0x420);
    dvd->header.fst_offset   = vgcm_read_be32(hdr + 0x424);
    dvd->header.fst_size     = vgcm_read_be32(hdr + 0x428);
    dvd->header.fst_max_size = vgcm_read_be32(hdr + 0x42C);

    if (dvd->header.fst_size < 12u ||
        (uint64_t)dvd->header.fst_offset + (uint64_t)dvd->header.fst_size > dvd->iso_size) {
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_BAD_FORMAT;
        return NULL;
    }

    uint8_t *fst_buf = (uint8_t *)malloc(dvd->header.fst_size);
    if (!fst_buf) {
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_NO_MEM;
        return NULL;
    }

    if (fseek(fp, (long)dvd->header.fst_offset, SEEK_SET) != 0 ||
        fread(fst_buf, 1, dvd->header.fst_size, fp) != dvd->header.fst_size) {
        free(fst_buf);
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }

    bool ok = parse_iso_fst(dvd, fst_buf, dvd->header.fst_size);
    free(fst_buf);
    if (!ok || !dvd_start_worker(dvd)) {
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = ok ? VGCM_ERR_NO_MEM : VGCM_ERR_BAD_FORMAT;
        return NULL;
    }
    return dvd;
}

static bool scan_dir_recursive(VgcmDvd *dvd, const char *host_dir, const char *gc_prefix) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID dfd = sceIoDopen(host_dir);
    if (dfd < 0) return false;
    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    while (sceIoDread(dfd, &ent) > 0) {
        if (strcmp(ent.d_name, ".") == 0 || strcmp(ent.d_name, "..") == 0) continue;
        char child_host[1024];
        char child_gc[512];
        snprintf(child_host, sizeof(child_host), "%s/%s", host_dir, ent.d_name);
        if (strcmp(gc_prefix, "/") == 0) {
            snprintf(child_gc, sizeof(child_gc), "/%s", ent.d_name);
        } else {
            snprintf(child_gc, sizeof(child_gc), "%s/%s", gc_prefix, ent.d_name);
        }
        bool is_dir = SCE_S_ISDIR(ent.d_stat.st_mode);
        DvdFstNode node;
        memset(&node, 0, sizeof(node));
        node.is_dir = is_dir;
        node.length = is_dir ? 0u : (uint32_t)ent.d_stat.st_size;
        normalize_gc_path(child_gc, node.path, sizeof(node.path));
        snprintf(node.host_path, sizeof(node.host_path), "%.511s", child_host);
        uint32_t idx = dvd->node_count;
        if (!dvd_push_node(dvd, &node)) {
            sceIoDclose(dfd);
            return false;
        }
        if (is_dir) {
            if (!scan_dir_recursive(dvd, child_host, node.path)) {
                sceIoDclose(dfd);
                return false;
            }
            dvd->nodes[idx].length = dvd->node_count;
        }
        memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(dfd);
    return true;
#else
    DIR *dp = opendir(host_dir);
    if (!dp) return false;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char child_host[1024];
        char child_gc[512];
        snprintf(child_host, sizeof(child_host), "%s/%s", host_dir, de->d_name);
        if (strcmp(gc_prefix, "/") == 0) {
            snprintf(child_gc, sizeof(child_gc), "/%s", de->d_name);
        } else {
            snprintf(child_gc, sizeof(child_gc), "%s/%s", gc_prefix, de->d_name);
        }
        struct stat st;
        if (stat(child_host, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        DvdFstNode node;
        memset(&node, 0, sizeof(node));
        node.is_dir = is_dir;
        node.length = is_dir ? 0u : (uint32_t)st.st_size;
        normalize_gc_path(child_gc, node.path, sizeof(node.path));
        snprintf(node.host_path, sizeof(node.host_path), "%.511s", child_host);
        uint32_t idx = dvd->node_count;
        if (!dvd_push_node(dvd, &node)) {
            closedir(dp);
            return false;
        }
        if (is_dir) {
            if (!scan_dir_recursive(dvd, child_host, node.path)) {
                closedir(dp);
                return false;
            }
            dvd->nodes[idx].length = dvd->node_count;
        }
    }
    closedir(dp);
    return true;
#endif
}

VgcmDvd *vgcm_dvd_mount_dir(const char *root_dir, VgcmResult *out_err) {
    if (out_err) *out_err = VGCM_OK;
    if (!root_dir || !root_dir[0]) {
        if (out_err) *out_err = VGCM_ERR_INVALID_ARG;
        return NULL;
    }

    VgcmDvd *dvd = (VgcmDvd *)calloc(1, sizeof(VgcmDvd));
    if (!dvd) {
        if (out_err) *out_err = VGCM_ERR_NO_MEM;
        return NULL;
    }
    dvd->is_iso = false;
    snprintf(dvd->header.game_id, sizeof(dvd->header.game_id), "DIRMNT");
    snprintf(dvd->header.game_name, sizeof(dvd->header.game_name), "Extracted Directory");
    dvd->header.magic = VGCM_DISC_MAGIC_GC;

    DvdFstNode root;
    memset(&root, 0, sizeof(root));
    root.is_dir = true;
    strcpy(root.path, "/");
    snprintf(root.host_path, sizeof(root.host_path), "%s", root_dir);
    if (!dvd_push_node(dvd, &root) || !scan_dir_recursive(dvd, root_dir, "/")) {
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }
    dvd->nodes[0].length = dvd->node_count;

    if (!dvd_start_worker(dvd)) {
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_NO_MEM;
        return NULL;
    }
    return dvd;
}

void vgcm_dvd_unmount(VgcmDvd *dvd) {
    if (!dvd) return;
    if (dvd->worker) {
        dvd->stop_worker = true;
        dvd_signal_worker(dvd);
        vgcm_thread_join_and_destroy(dvd->worker);
        dvd->worker = NULL;
    }
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (dvd->wake_sema >= 0) {
        sceKernelDeleteSema(dvd->wake_sema);
        dvd->wake_sema = -1;
    }
#else
    if (dvd->wake_inited) {
        pthread_cond_destroy(&dvd->wake_cond);
        pthread_mutex_destroy(&dvd->wake_mtx);
        dvd->wake_inited = false;
    }
#endif
    if (dvd->q_mtx) vgcm_mutex_destroy(dvd->q_mtx);
    if (dvd->io_mtx) vgcm_mutex_destroy(dvd->io_mtx);
    if (dvd->iso_fp) fclose(dvd->iso_fp);
    free(dvd->nodes);
    free(dvd);
}

const VgcmDiscHeader *vgcm_dvd_get_header(const VgcmDvd *dvd) {
    return dvd ? &dvd->header : NULL;
}

uint32_t vgcm_dvd_entry_count(const VgcmDvd *dvd) {
    return dvd ? dvd->node_count : 0u;
}

VgcmResult vgcm_dvd_stat_entry(const VgcmDvd *dvd, int32_t entrynum, VgcmDvdEntry *out_entry) {
    if (!dvd || !out_entry) return VGCM_ERR_INVALID_ARG;
    if (entrynum < 0 || (uint32_t)entrynum >= dvd->node_count) return VGCM_ERR_OUT_OF_RANGE;
    const DvdFstNode *n = &dvd->nodes[entrynum];
    out_entry->entrynum = entrynum;
    out_entry->is_dir = n->is_dir;
    out_entry->offset = n->offset;
    out_entry->length = n->length;
    snprintf(out_entry->path, sizeof(out_entry->path), "%s", n->path);
    return VGCM_OK;
}

int32_t vgcm_dvd_convert_path_to_entrynum(const VgcmDvd *dvd, const char *path) {
    if (!dvd || !path || !path[0]) return -1;
    char norm[256];
    normalize_gc_path(path, norm, sizeof(norm));
    for (uint32_t i = 0; i < dvd->node_count; i++) {
        if (strcasecmp_ascii(dvd->nodes[i].path, norm) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

VgcmResult vgcm_dvd_fast_open(VgcmDvd *dvd, int32_t entrynum, VgcmDvdFile *out_file) {
    if (!dvd || !out_file) return VGCM_ERR_INVALID_ARG;
    if (entrynum < 0 || (uint32_t)entrynum >= dvd->node_count) return VGCM_ERR_NOT_FOUND;
    const DvdFstNode *n = &dvd->nodes[entrynum];
    if (n->is_dir) return VGCM_ERR_INVALID_ARG;
    memset(out_file, 0, sizeof(*out_file));
    out_file->dvd = dvd;
    out_file->entrynum = entrynum;
    out_file->offset = n->offset;
    out_file->length = n->length;
    snprintf(out_file->host_path, sizeof(out_file->host_path), "%s", n->host_path);
    return VGCM_OK;
}

VgcmResult vgcm_dvd_open(VgcmDvd *dvd, const char *path, VgcmDvdFile *out_file) {
    int32_t entry = vgcm_dvd_convert_path_to_entrynum(dvd, path);
    if (entry < 0) return VGCM_ERR_NOT_FOUND;
    return vgcm_dvd_fast_open(dvd, entry, out_file);
}

void vgcm_dvd_close(VgcmDvdFile *file) {
    if (file) memset(file, 0, sizeof(*file));
}

int32_t vgcm_dvd_read_raw(VgcmDvd *dvd, void *dst, uint32_t length, uint64_t disc_offset) {
    if (!dvd || !dst) return VGCM_ERR_INVALID_ARG;
    if (!dvd->is_iso || !dvd->iso_fp) return VGCM_ERR_UNSUPPORTED;
    if (disc_offset >= dvd->iso_size) return 0;
    if ((uint64_t)length > dvd->iso_size - disc_offset) {
        length = (uint32_t)(dvd->iso_size - disc_offset);
    }
    if (length == 0u) return 0;

    vgcm_mutex_lock(dvd->io_mtx);
    int32_t res = VGCM_ERR_IO;
    if (fseek(dvd->iso_fp, (long)disc_offset, SEEK_SET) == 0) {
        size_t got = fread(dst, 1, length, dvd->iso_fp);
        res = (int32_t)got;
    }
    vgcm_mutex_unlock(dvd->io_mtx);
    return res;
}

int32_t vgcm_dvd_read_sync(VgcmDvdFile *file, void *dst, uint32_t length, uint32_t offset) {
    if (!file || !file->dvd || !dst) return VGCM_ERR_INVALID_ARG;
    if (offset >= file->length) return 0;
    if (length > file->length - offset) length = file->length - offset;
    if (length == 0u) return 0;

    if (file->dvd->is_iso) {
        return vgcm_dvd_read_raw(file->dvd, dst, length,
                                 (uint64_t)file->offset + (uint64_t)offset);
    }

    FILE *fp = fopen(file->host_path, "rb");
    if (!fp) return VGCM_ERR_IO;
    int32_t res = VGCM_ERR_IO;
    if (fseek(fp, (long)offset, SEEK_SET) == 0) {
        res = (int32_t)fread(dst, 1, length, fp);
    }
    fclose(fp);
    return res;
}

VgcmDvdAsyncReq *vgcm_dvd_read_async(VgcmDvdFile *file, void *dst, uint32_t length, uint32_t offset,
                                     VgcmDvdCallback cb, void *user) {
    if (!file || !file->dvd || !dst) return NULL;
    VgcmDvdAsyncReq *req = (VgcmDvdAsyncReq *)calloc(1, sizeof(VgcmDvdAsyncReq));
    if (!req) return NULL;
    req->file = *file;
    req->dst = dst;
    req->length = length;
    req->offset = offset;
    req->cb = cb;
    req->user = user;
    req->status = VGCM_DVD_STATE_BUSY;
    req->result = 0;

    VgcmDvd *dvd = file->dvd;
    vgcm_mutex_lock(dvd->q_mtx);
    if (dvd->q_tail) {
        dvd->q_tail->next = req;
        dvd->q_tail = req;
    } else {
        dvd->q_head = req;
        dvd->q_tail = req;
    }
    vgcm_mutex_unlock(dvd->q_mtx);
    dvd_signal_worker(dvd);
    return req;
}

VgcmDvdStatus vgcm_dvd_req_status(const VgcmDvdAsyncReq *req) {
    if (!req) return VGCM_DVD_STATE_ERROR;
    return (VgcmDvdStatus)req->status;
}

int32_t vgcm_dvd_req_wait(VgcmDvdAsyncReq *req) {
    if (!req) return VGCM_ERR_INVALID_ARG;
    while (req->status == VGCM_DVD_STATE_BUSY) {
        vgcm_os_sleep_us(500u);
    }
    return req->result;
}

void vgcm_dvd_req_free(VgcmDvdAsyncReq *req) {
    if (!req) return;
    if (req->status == VGCM_DVD_STATE_BUSY) {
        vgcm_dvd_req_wait(req);
    }
    free(req);
}

/* SPDX-License-Identifier: MIT */
#if defined(VITAGCM_HOST_ONLY) || !defined(__vita__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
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
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif
#endif

typedef struct DvdFstNode {
    bool     is_dir;
    uint32_t offset;       /* Raw FST offset (for VgcmDvdEntry / VgcmDvdFile compatibility) */
    uint64_t disc_offset;  /* True 64-bit byte offset on disc (scaled << 2 on Wii ISOs) */
    uint32_t length;
    char     path[256];
    char     host_path[512];
} DvdFstNode;

#define VGCM_ASYNC_POOL_SLOTS 32u
#define VGCM_FD_CACHE_SLOTS   16u
#define VGCM_ISO_CACHE_SLOTS  2u
#define VGCM_ISO_CACHE_SIZE   65536u
#define VGCM_ISO_SMALL_THRESH 16384u

struct VgcmDvdAsyncReq {
    VgcmDvd         *owner;
    VgcmDvdFile      file;
    void            *dst;
    uint32_t         length;
    uint32_t         offset;
    VgcmDvdCallback  cb;
    void            *user;
    int32_t          status;
    int32_t          result;
    bool             from_pool;
    bool             in_use;
    uint32_t         slot_mask;
    struct VgcmDvdAsyncReq *next;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID           done_sema;     /* Used only for heap overflow fallback (>32 concurrent) */
    bool             sema_consumed;
#else
    pthread_mutex_t  done_mtx;      /* Used only for heap overflow fallback */
    pthread_cond_t   done_cond;
    bool             done_flag;
#endif
};

typedef struct DvdFdCacheEntry {
    int32_t  entrynum;
    uint64_t lru_tick;
    uint32_t refcount;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID   fd;
#elif !defined(_WIN32)
    int      fd;
#else
    FILE    *fp;
#endif
} DvdFdCacheEntry;

typedef struct DvdIsoCacheSlot {
    uint64_t base_off;
    uint32_t valid_len;
    uint64_t lru_tick;
    bool     filling;
    uint8_t *data;
} DvdIsoCacheSlot;

struct VgcmDvd {
    bool             is_iso;
    bool             is_wii;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID           iso_fd;
#else
    FILE            *iso_fp;
#endif
    uint64_t         iso_size;
    uint64_t         dol_offset64;
    uint64_t         fst_offset64;
    VgcmDiscHeader   header;
    DvdFstNode      *nodes;
    uint32_t         node_count;
    uint32_t         node_cap;
    int32_t         *path_ht;       /* Case-folded FNV-1a open-addressed hash table (-1 = empty) */
    uint32_t         path_ht_mask;  /* table_size - 1 */
    VgcmMutex       *io_mtx;
    VgcmThread      *worker;
    bool             stop_worker;
    VgcmDvdAsyncReq *q_head;
    VgcmDvdAsyncReq *q_tail;

    /* 32-slot pre-allocated async request pool + single shared completion EventFlag/cond */
    VgcmDvdAsyncReq  req_pool[VGCM_ASYNC_POOL_SLOTS];
    uint32_t         pool_done_bits;

    /* 16-entry LRU open-fd cache for directory mode */
    DvdFdCacheEntry  fd_cache[VGCM_FD_CACHE_SLOTS];
    uint64_t         fd_lru_clock;

    /* 2x64 KiB read-ahead cache for small (<16 KiB) ISO reads */
    DvdIsoCacheSlot  iso_cache[VGCM_ISO_CACHE_SLOTS];
    uint64_t         iso_lru_clock;

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    VgcmMutex       *q_mtx;
    SceUID           wake_sema;
    SceUID           done_evf;      /* Single EventFlag: 1 bit per pool slot */
#else
    pthread_mutex_t  wake_mtx;
    pthread_cond_t   wake_cond;
    pthread_cond_t   pool_done_cond;
    bool             wake_inited;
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

static uint32_t fnv1a_lower(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (uint8_t)tolower((unsigned char)*s++);
        h *= 16777619u;
    }
    return h;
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

static bool dvd_build_path_hash(VgcmDvd *dvd) {
    free(dvd->path_ht);
    dvd->path_ht = NULL;
    dvd->path_ht_mask = 0u;
    if (dvd->node_count == 0u) return true;

    uint32_t cap = 16u;
    uint32_t min_cap = dvd->node_count * 2u;
    if (min_cap < dvd->node_count) return false; /* overflow */
    while (cap < min_cap && cap < (1u << 30)) {
        cap <<= 1;
    }
    int32_t *ht = (int32_t *)malloc((size_t)cap * sizeof(int32_t));
    if (!ht) return false;
    for (uint32_t i = 0; i < cap; ++i) ht[i] = -1;

    uint32_t mask = cap - 1u;
    for (uint32_t i = 0; i < dvd->node_count; ++i) {
        uint32_t slot = fnv1a_lower(dvd->nodes[i].path) & mask;
        for (;;) {
            if (ht[slot] < 0) {
                ht[slot] = (int32_t)i;
                break;
            }
            if (strcasecmp_ascii(dvd->nodes[ht[slot]].path, dvd->nodes[i].path) == 0) {
                break; /* preserve first match like linear scan */
            }
            slot = (slot + 1u) & mask;
        }
    }
    dvd->path_ht = ht;
    dvd->path_ht_mask = mask;
    return true;
}

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
static int32_t vita_pread_all(SceUID fd, void *dst, uint32_t length, uint64_t offset) {
    uint8_t *out = (uint8_t *)dst;
    uint32_t total = 0u;
    while (total < length) {
        int r = sceIoPread(fd, out + total, (SceSize)(length - total), (SceOff)(offset + total));
        if (r < 0) return (total > 0u) ? (int32_t)total : VGCM_ERR_IO;
        if (r == 0) break;
        total += (uint32_t)r;
    }
    return (int32_t)total;
}
#else
static bool host_fseek64(FILE *fp, uint64_t off, int whence) {
#if defined(_WIN32)
    return _fseeki64(fp, (__int64)off, whence) == 0;
#else
    return fseeko(fp, (off_t)off, whence) == 0;
#endif
}

static int64_t host_ftell64(FILE *fp) {
#if defined(_WIN32)
    return (int64_t)_ftelli64(fp);
#else
    return (int64_t)ftello(fp);
#endif
}

#if !defined(_WIN32)
static int32_t posix_pread_all(int fd, void *dst, uint32_t length, uint64_t offset) {
    uint8_t *out = (uint8_t *)dst;
    uint32_t total = 0u;
    while (total < length) {
        ssize_t r = pread(fd, out + total, (size_t)(length - total), (off_t)(offset + total));
        if (r < 0) return (total > 0u) ? (int32_t)total : VGCM_ERR_IO;
        if (r == 0) break;
        total += (uint32_t)r;
    }
    return (int32_t)total;
}
#endif
#endif

static void dvd_worker_loop(void *arg) {
    VgcmDvd *dvd = (VgcmDvd *)arg;
    for (;;) {
        VgcmDvdAsyncReq *req = NULL;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        vgcm_mutex_lock(dvd->q_mtx);
        req = dvd->q_head;
        if (req) {
            dvd->q_head = req->next;
            if (!dvd->q_head) dvd->q_tail = NULL;
            req->next = NULL;
        }
        bool stopping = dvd->stop_worker;
        vgcm_mutex_unlock(dvd->q_mtx);

        if (!req) {
            if (stopping) break;
            sceKernelWaitSema(dvd->wake_sema, 1, NULL);
            continue;
        }
#else
        pthread_mutex_lock(&dvd->wake_mtx);
        while (!dvd->q_head && !dvd->stop_worker) {
            pthread_cond_wait(&dvd->wake_cond, &dvd->wake_mtx);
        }
        req = dvd->q_head;
        if (req) {
            dvd->q_head = req->next;
            if (!dvd->q_head) dvd->q_tail = NULL;
            req->next = NULL;
        }
        bool stopping = (!req && dvd->stop_worker);
        pthread_mutex_unlock(&dvd->wake_mtx);

        if (stopping) break;
        if (!req) continue;
#endif

        int32_t n = vgcm_dvd_read_sync(&req->file, req->dst, req->length, req->offset);
        req->result = n;
        if (req->cb) {
            req->cb(n, &req->file, req->user);
        }
        int32_t final_status = (n >= 0) ? VGCM_DVD_STATE_DONE : VGCM_DVD_STATE_ERROR;

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        __atomic_store_n(&req->status, final_status, __ATOMIC_RELEASE);
        if (req->from_pool) {
            sceKernelSetEventFlag(dvd->done_evf, req->slot_mask);
        } else {
            sceKernelSignalSema(req->done_sema, 1);
        }
#else
        if (req->from_pool) {
            pthread_mutex_lock(&dvd->wake_mtx);
            dvd->pool_done_bits |= req->slot_mask;
            __atomic_store_n(&req->status, final_status, __ATOMIC_RELEASE);
            pthread_cond_broadcast(&dvd->pool_done_cond);
            pthread_mutex_unlock(&dvd->wake_mtx);
        } else {
            pthread_mutex_lock(&req->done_mtx);
            req->done_flag = true;
            __atomic_store_n(&req->status, final_status, __ATOMIC_RELEASE);
            pthread_cond_broadcast(&req->done_cond);
            pthread_mutex_unlock(&req->done_mtx);
        }
#endif
    }
}

static bool dvd_start_worker(VgcmDvd *dvd) {
    dvd->io_mtx = vgcm_mutex_create("vgcm_dvd_io");
    if (!dvd->io_mtx) return false;

    for (uint32_t i = 0; i < VGCM_FD_CACHE_SLOTS; ++i) {
        dvd->fd_cache[i].entrynum = -1;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        dvd->fd_cache[i].fd = -1;
#elif !defined(_WIN32)
        dvd->fd_cache[i].fd = -1;
#else
        dvd->fd_cache[i].fp = NULL;
#endif
    }

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    dvd->q_mtx = vgcm_mutex_create("vgcm_dvd_q");
    if (!dvd->q_mtx) return false;
    dvd->wake_sema = sceKernelCreateSema("vgcm_dvd_wake", 0, 0, 65535, NULL);
    if (dvd->wake_sema < 0) return false;
    dvd->done_evf = sceKernelCreateEventFlag("vgcm_dvd_evf", SCE_EVENT_WAITMULTIPLE, 0, NULL);
    if (dvd->done_evf < 0) return false;
#else
    if (pthread_mutex_init(&dvd->wake_mtx, NULL) != 0) return false;
    if (pthread_cond_init(&dvd->wake_cond, NULL) != 0) {
        pthread_mutex_destroy(&dvd->wake_mtx);
        return false;
    }
    if (pthread_cond_init(&dvd->pool_done_cond, NULL) != 0) {
        pthread_cond_destroy(&dvd->wake_cond);
        pthread_mutex_destroy(&dvd->wake_mtx);
        return false;
    }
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
    uint32_t shift = dvd->is_wii ? 2u : 0u;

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
        uint32_t raw_offset = vgcm_read_be32(ent + 4);
        uint32_t length = vgcm_read_be32(ent + 8);

        DvdFstNode node;
        memset(&node, 0, sizeof(node));
        node.is_dir = (flags != 0);
        node.offset = raw_offset;
        node.disc_offset = node.is_dir ? 0ull : ((uint64_t)raw_offset << shift);
        node.length = length;

        if (i == 0) {
            strcpy(node.path, "/");
        } else {
            const char *name = "";
            if (name_off < str_table_len) {
                const char *cand = str_table + name_off;
                if (!memchr(cand, '\0', str_table_len - name_off)) {
                    return false; /* Unterminated FST string entry */
                }
                name = cand;
            }
            char raw_path[512];
            if (cur_len == 0) {
                snprintf(raw_path, sizeof(raw_path), "/%.254s", name);
            } else {
                snprintf(raw_path, sizeof(raw_path), "%.255s/%.254s", cur_path, name);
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

    uint8_t hdr[VGCM_DVD_HEADER_SIZE];
    uint64_t iso_size = 0ull;

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID fd = sceIoOpen(iso_path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }
    SceOff fsz = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (fsz < (SceOff)VGCM_DVD_HEADER_SIZE) {
        sceIoClose(fd);
        if (out_err) *out_err = (fsz < 0) ? VGCM_ERR_IO : VGCM_ERR_BAD_FORMAT;
        return NULL;
    }
    iso_size = (uint64_t)fsz;
    if (vita_pread_all(fd, hdr, (uint32_t)sizeof(hdr), 0ull) != (int32_t)sizeof(hdr)) {
        sceIoClose(fd);
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }
#else
    FILE *fp = fopen(iso_path, "rb");
    if (!fp) {
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }
    if (!host_fseek64(fp, 0ull, SEEK_END)) {
        fclose(fp);
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }
    int64_t fsz = host_ftell64(fp);
    if (fsz < (int64_t)VGCM_DVD_HEADER_SIZE) {
        fclose(fp);
        if (out_err) *out_err = (fsz < 0) ? VGCM_ERR_IO : VGCM_ERR_BAD_FORMAT;
        return NULL;
    }
    iso_size = (uint64_t)fsz;
    if (!host_fseek64(fp, 0ull, SEEK_SET) || fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        fclose(fp);
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }
#endif

    uint32_t gc_magic  = vgcm_read_be32(hdr + 0x1C);
    uint32_t wii_magic = vgcm_read_be32(hdr + 0x18);
    if (gc_magic != VGCM_DISC_MAGIC_GC && wii_magic != VGCM_DISC_MAGIC_WII) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        sceIoClose(fd);
#else
        fclose(fp);
#endif
        if (out_err) *out_err = VGCM_ERR_BAD_FORMAT;
        return NULL;
    }

    VgcmDvd *dvd = (VgcmDvd *)calloc(1, sizeof(VgcmDvd));
    if (!dvd) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        sceIoClose(fd);
#else
        fclose(fp);
#endif
        if (out_err) *out_err = VGCM_ERR_NO_MEM;
        return NULL;
    }
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    dvd->wake_sema = -1;
    dvd->iso_fd    = fd;
#else
    dvd->iso_fp    = fp;
#endif

    bool is_wii = (gc_magic != VGCM_DISC_MAGIC_GC && wii_magic == VGCM_DISC_MAGIC_WII);
    uint32_t shift = is_wii ? 2u : 0u;

    dvd->is_iso   = true;
    dvd->is_wii   = is_wii;
    dvd->iso_size = iso_size;
    memcpy(dvd->header.game_id, hdr + 0x00, 6);
    dvd->header.game_id[6] = '\0';
    dvd->header.disc_number     = hdr[0x06];
    dvd->header.disc_version    = hdr[0x07];
    dvd->header.audio_streaming = hdr[0x08];
    dvd->header.stream_buf_size = hdr[0x09];
    dvd->header.magic           = is_wii ? wii_magic : gc_magic;
    memcpy(dvd->header.game_name, hdr + 0x20, 64);
    dvd->header.game_name[64]   = '\0';

    uint32_t raw_dol_off = vgcm_read_be32(hdr + 0x420);
    uint32_t raw_fst_off = vgcm_read_be32(hdr + 0x424);
    uint32_t raw_fst_sz  = vgcm_read_be32(hdr + 0x428);
    uint32_t raw_fst_max = vgcm_read_be32(hdr + 0x42C);

    dvd->dol_offset64 = (uint64_t)raw_dol_off << shift;
    dvd->fst_offset64 = (uint64_t)raw_fst_off << shift;
    uint64_t fst_size64 = (uint64_t)raw_fst_sz << shift;
    uint64_t fst_max64  = (uint64_t)raw_fst_max << shift;

    dvd->header.dol_offset   = (uint32_t)dvd->dol_offset64;
    dvd->header.fst_offset   = (uint32_t)dvd->fst_offset64;
    dvd->header.fst_size     = (fst_size64 <= UINT32_MAX) ? (uint32_t)fst_size64 : 0u;
    dvd->header.fst_max_size = (fst_max64 <= UINT32_MAX) ? (uint32_t)fst_max64 : 0u;

    if (fst_size64 < 12ull || fst_size64 > (64ull * 1024ull * 1024ull) ||
        dvd->fst_offset64 > dvd->iso_size || fst_size64 > dvd->iso_size - dvd->fst_offset64) {
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_BAD_FORMAT;
        return NULL;
    }

    uint32_t fst_size = (uint32_t)fst_size64;
    uint8_t *fst_buf = (uint8_t *)malloc(fst_size);
    if (!fst_buf) {
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_NO_MEM;
        return NULL;
    }

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    bool read_ok = (vita_pread_all(dvd->iso_fd, fst_buf, fst_size, dvd->fst_offset64) == (int32_t)fst_size);
#else
    bool read_ok = (host_fseek64(dvd->iso_fp, dvd->fst_offset64, SEEK_SET) &&
                    fread(fst_buf, 1, fst_size, dvd->iso_fp) == fst_size);
#endif
    if (!read_ok) {
        free(fst_buf);
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_IO;
        return NULL;
    }

    bool ok = parse_iso_fst(dvd, fst_buf, fst_size);
    free(fst_buf);
    if (!ok || !dvd_build_path_hash(dvd) || !dvd_start_worker(dvd)) {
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
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    dvd->wake_sema = -1;
    dvd->iso_fd    = -1;
#endif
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

    if (!dvd_build_path_hash(dvd) || !dvd_start_worker(dvd)) {
        vgcm_dvd_unmount(dvd);
        if (out_err) *out_err = VGCM_ERR_NO_MEM;
        return NULL;
    }
    return dvd;
}

void vgcm_dvd_unmount(VgcmDvd *dvd) {
    if (!dvd) return;
    if (dvd->worker) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        vgcm_mutex_lock(dvd->q_mtx);
        dvd->stop_worker = true;
        vgcm_mutex_unlock(dvd->q_mtx);
        if (dvd->wake_sema >= 0) sceKernelSignalSema(dvd->wake_sema, 1);
#else
        pthread_mutex_lock(&dvd->wake_mtx);
        dvd->stop_worker = true;
        pthread_cond_broadcast(&dvd->wake_cond);
        pthread_mutex_unlock(&dvd->wake_mtx);
#endif
        vgcm_thread_join_and_destroy(dvd->worker);
        dvd->worker = NULL;
    }
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (dvd->done_evf >= 0) {
        sceKernelDeleteEventFlag(dvd->done_evf);
        dvd->done_evf = -1;
    }
    if (dvd->wake_sema >= 0) {
        sceKernelDeleteSema(dvd->wake_sema);
        dvd->wake_sema = -1;
    }
    if (dvd->q_mtx) vgcm_mutex_destroy(dvd->q_mtx);
    if (dvd->iso_fd >= 0) {
        sceIoClose(dvd->iso_fd);
        dvd->iso_fd = -1;
    }
#else
    if (dvd->wake_inited) {
        pthread_cond_destroy(&dvd->pool_done_cond);
        pthread_cond_destroy(&dvd->wake_cond);
        pthread_mutex_destroy(&dvd->wake_mtx);
        dvd->wake_inited = false;
    }
    if (dvd->iso_fp) {
        fclose(dvd->iso_fp);
        dvd->iso_fp = NULL;
    }
#endif
    for (uint32_t i = 0; i < VGCM_FD_CACHE_SLOTS; ++i) {
        if (dvd->fd_cache[i].entrynum >= 0) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
            if (dvd->fd_cache[i].fd >= 0) sceIoClose(dvd->fd_cache[i].fd);
            dvd->fd_cache[i].fd = -1;
#elif !defined(_WIN32)
            if (dvd->fd_cache[i].fd >= 0) close(dvd->fd_cache[i].fd);
            dvd->fd_cache[i].fd = -1;
#else
            if (dvd->fd_cache[i].fp) fclose(dvd->fd_cache[i].fp);
            dvd->fd_cache[i].fp = NULL;
#endif
            dvd->fd_cache[i].entrynum = -1;
        }
    }
    for (uint32_t i = 0; i < VGCM_ISO_CACHE_SLOTS; ++i) {
        free(dvd->iso_cache[i].data);
        dvd->iso_cache[i].data = NULL;
    }
    if (dvd->io_mtx) vgcm_mutex_destroy(dvd->io_mtx);
    free(dvd->path_ht);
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
    if (dvd->path_ht) {
        uint32_t slot = fnv1a_lower(norm) & dvd->path_ht_mask;
        for (;;) {
            int32_t idx = dvd->path_ht[slot];
            if (idx < 0) return -1;
            if (strcasecmp_ascii(dvd->nodes[idx].path, norm) == 0) {
                return idx;
            }
            slot = (slot + 1u) & dvd->path_ht_mask;
        }
    }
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
    out_file->dvd      = dvd;
    out_file->entrynum = entrynum;
    out_file->offset   = n->offset;
    out_file->length   = n->length;
    out_file->host_fd  = (intptr_t)-1;
    snprintf(out_file->host_path, sizeof(out_file->host_path), "%s", n->host_path);

    if (!dvd->is_iso && out_file->host_path[0]) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        SceUID fd = sceIoOpen(out_file->host_path, SCE_O_RDONLY, 0);
        if (fd >= 0) out_file->host_fd = (intptr_t)fd;
#elif !defined(_WIN32)
        int fd = open(out_file->host_path, O_RDONLY);
        if (fd >= 0) out_file->host_fd = (intptr_t)fd;
#else
        FILE *fp = fopen(out_file->host_path, "rb");
        if (fp) out_file->host_fd = (intptr_t)fp;
#endif
    }
    return VGCM_OK;
}

VgcmResult vgcm_dvd_open(VgcmDvd *dvd, const char *path, VgcmDvdFile *out_file) {
    int32_t entry = vgcm_dvd_convert_path_to_entrynum(dvd, path);
    if (entry < 0) return VGCM_ERR_NOT_FOUND;
    return vgcm_dvd_fast_open(dvd, entry, out_file);
}

void vgcm_dvd_close(VgcmDvdFile *file) {
    if (!file) return;
    if (file->host_fd != (intptr_t)-1 && file->host_fd != (intptr_t)0 && file->dvd && !file->dvd->is_iso) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        sceIoClose((SceUID)file->host_fd);
#elif !defined(_WIN32)
        close((int)file->host_fd);
#else
        fclose((FILE *)file->host_fd);
#endif
    }
    memset(file, 0, sizeof(*file));
    file->host_fd = (intptr_t)-1;
}

static int32_t dvd_iso_read_uncached(VgcmDvd *dvd, void *dst, uint32_t length, uint64_t disc_offset) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    /* Stateless sceIoPread on Vita: zero io_mtx lock! */
    return vita_pread_all(dvd->iso_fd, dst, length, disc_offset);
#else
    vgcm_mutex_lock(dvd->io_mtx);
    int32_t res = VGCM_ERR_IO;
    if (host_fseek64(dvd->iso_fp, disc_offset, SEEK_SET)) {
        size_t got = fread(dst, 1, length, dvd->iso_fp);
        res = (int32_t)got;
    }
    vgcm_mutex_unlock(dvd->io_mtx);
    return res;
#endif
}

int32_t vgcm_dvd_read_raw(VgcmDvd *dvd, void *dst, uint32_t length, uint64_t disc_offset) {
    if (!dvd || !dst) return VGCM_ERR_INVALID_ARG;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (!dvd->is_iso || dvd->iso_fd < 0) return VGCM_ERR_UNSUPPORTED;
#else
    if (!dvd->is_iso || !dvd->iso_fp) return VGCM_ERR_UNSUPPORTED;
#endif
    if (disc_offset >= dvd->iso_size) return 0;
    if ((uint64_t)length > dvd->iso_size - disc_offset) {
        length = (uint32_t)(dvd->iso_size - disc_offset);
    }
    if (length == 0u) return 0;

    /* Large reads (>= 16 KiB) bypass read-ahead cache (and skip io_mtx completely on Vita) */
    if (length >= VGCM_ISO_SMALL_THRESH) {
        return dvd_iso_read_uncached(dvd, dst, length, disc_offset);
    }

    /* 2x64 KiB read-ahead cache for small (<16 KiB) ISO reads */
    vgcm_mutex_lock(dvd->io_mtx);
    for (uint32_t i = 0; i < VGCM_ISO_CACHE_SLOTS; ++i) {
        DvdIsoCacheSlot *s = &dvd->iso_cache[i];
        if (s->data && !s->filling && s->valid_len > 0u &&
            disc_offset >= s->base_off &&
            disc_offset - s->base_off <= (uint64_t)s->valid_len &&
            (uint64_t)length <= (uint64_t)s->valid_len - (disc_offset - s->base_off)) {
            s->lru_tick = ++dvd->iso_lru_clock;
            memcpy(dst, s->data + (size_t)(disc_offset - s->base_off), length);
            vgcm_mutex_unlock(dvd->io_mtx);
            return (int32_t)length;
        }
    }

    /* Pick LRU non-filling slot to refill */
    int victim = -1;
    uint64_t best_tick = UINT64_MAX;
    for (uint32_t i = 0; i < VGCM_ISO_CACHE_SLOTS; ++i) {
        if (!dvd->iso_cache[i].filling && dvd->iso_cache[i].lru_tick < best_tick) {
            best_tick = dvd->iso_cache[i].lru_tick;
            victim = (int)i;
        }
    }
    if (victim < 0) {
        vgcm_mutex_unlock(dvd->io_mtx);
        return dvd_iso_read_uncached(dvd, dst, length, disc_offset);
    }

    DvdIsoCacheSlot *slot = &dvd->iso_cache[victim];
    if (!slot->data) {
        slot->data = (uint8_t *)malloc(VGCM_ISO_CACHE_SIZE);
        if (!slot->data) {
            vgcm_mutex_unlock(dvd->io_mtx);
            return dvd_iso_read_uncached(dvd, dst, length, disc_offset);
        }
    }
    slot->filling   = true;
    slot->valid_len = 0u;
    uint8_t *slot_buf = slot->data;
    vgcm_mutex_unlock(dvd->io_mtx);

    uint64_t avail = dvd->iso_size - disc_offset;
    uint32_t to_fetch = (avail > (uint64_t)VGCM_ISO_CACHE_SIZE) ? VGCM_ISO_CACHE_SIZE : (uint32_t)avail;
    int32_t got = dvd_iso_read_uncached(dvd, slot_buf, to_fetch, disc_offset);

    vgcm_mutex_lock(dvd->io_mtx);
    slot->filling = false;
    if (got <= 0) {
        slot->valid_len = 0u;
        vgcm_mutex_unlock(dvd->io_mtx);
        return got;
    }
    slot->base_off  = disc_offset;
    slot->valid_len = (uint32_t)got;
    slot->lru_tick  = ++dvd->iso_lru_clock;
    uint32_t take = ((uint32_t)got < length) ? (uint32_t)got : length;
    memcpy(dst, slot_buf, take);
    vgcm_mutex_unlock(dvd->io_mtx);
    return (int32_t)take;
}

#if (defined(__vita__) && !defined(VITAGCM_HOST_ONLY)) || !defined(_WIN32)
/* 16-entry LRU open-fd cache for directory mode (kills open/close per async chunk) */
static int dvd_fd_cache_acquire(VgcmDvd *dvd, int32_t entrynum, const char *path, intptr_t *out_fd) {
    vgcm_mutex_lock(dvd->io_mtx);
    for (uint32_t i = 0; i < VGCM_FD_CACHE_SLOTS; ++i) {
        DvdFdCacheEntry *e = &dvd->fd_cache[i];
        if (e->entrynum == entrynum && e->fd >= 0) {
            e->lru_tick = ++dvd->fd_lru_clock;
            e->refcount++;
            *out_fd = (intptr_t)e->fd;
            vgcm_mutex_unlock(dvd->io_mtx);
            return (int)i;
        }
    }
    vgcm_mutex_unlock(dvd->io_mtx);

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
#else
    int fd = open(path, O_RDONLY);
#endif
    if (fd < 0) return -2;

    vgcm_mutex_lock(dvd->io_mtx);
    /* Check if another thread inserted the same entrynum while we opened */
    for (uint32_t i = 0; i < VGCM_FD_CACHE_SLOTS; ++i) {
        DvdFdCacheEntry *e = &dvd->fd_cache[i];
        if (e->entrynum == entrynum && e->fd >= 0) {
            e->lru_tick = ++dvd->fd_lru_clock;
            e->refcount++;
            *out_fd = (intptr_t)e->fd;
            vgcm_mutex_unlock(dvd->io_mtx);
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
            sceIoClose(fd);
#else
            close(fd);
#endif
            return (int)i;
        }
    }
    int victim = -1;
    uint64_t best_tick = UINT64_MAX;
    for (uint32_t i = 0; i < VGCM_FD_CACHE_SLOTS; ++i) {
        DvdFdCacheEntry *e = &dvd->fd_cache[i];
        if (e->refcount == 0u && e->lru_tick < best_tick) {
            best_tick = e->lru_tick;
            victim = (int)i;
            if (e->entrynum < 0) break;
        }
    }
    if (victim >= 0) {
        DvdFdCacheEntry *e = &dvd->fd_cache[victim];
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        SceUID old_fd = e->fd;
#else
        int old_fd = e->fd;
#endif
        e->entrynum = entrynum;
        e->fd       = fd;
        e->lru_tick = ++dvd->fd_lru_clock;
        e->refcount = 1u;
        *out_fd = (intptr_t)fd;
        vgcm_mutex_unlock(dvd->io_mtx);
        if (old_fd >= 0) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
            sceIoClose(old_fd);
#else
            close(old_fd);
#endif
        }
        return victim;
    }
    vgcm_mutex_unlock(dvd->io_mtx);
    /* All 16 cache slots actively in-flight: caller owns transient fd (slot = -1) */
    *out_fd = (intptr_t)fd;
    return -1;
}

static void dvd_fd_cache_release(VgcmDvd *dvd, int slot, intptr_t fd) {
    if (slot >= 0) {
        vgcm_mutex_lock(dvd->io_mtx);
        if (dvd->fd_cache[slot].refcount > 0u) dvd->fd_cache[slot].refcount--;
        vgcm_mutex_unlock(dvd->io_mtx);
    } else if (fd >= 0) {
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        sceIoClose((SceUID)fd);
#else
        close((int)fd);
#endif
    }
}
#endif

int32_t vgcm_dvd_read_sync(VgcmDvdFile *file, void *dst, uint32_t length, uint32_t offset) {
    if (!file || !file->dvd || !dst) return VGCM_ERR_INVALID_ARG;
    if (offset >= file->length) return 0;
    if (length > file->length - offset) length = file->length - offset;
    if (length == 0u) return 0;

    if (file->dvd->is_iso) {
        uint64_t base_off = (file->entrynum >= 0 && (uint32_t)file->entrynum < file->dvd->node_count)
            ? file->dvd->nodes[file->entrynum].disc_offset
            : ((uint64_t)file->offset << (file->dvd->is_wii ? 2u : 0u));
        return vgcm_dvd_read_raw(file->dvd, dst, length, base_off + (uint64_t)offset);
    }

    /* Directory mode: reuse caller handle or 16-entry LRU open-fd cache (zero open/close per chunk!) */
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (file->host_fd >= 0) {
        return vita_pread_all((SceUID)file->host_fd, dst, length, (uint64_t)offset);
    }
    intptr_t cfd = -1;
    int slot = dvd_fd_cache_acquire(file->dvd, file->entrynum, file->host_path, &cfd);
    if (slot == -2) return VGCM_ERR_IO;
    int32_t res = vita_pread_all((SceUID)cfd, dst, length, (uint64_t)offset);
    dvd_fd_cache_release(file->dvd, slot, cfd);
    return res;
#elif !defined(_WIN32)
    if (file->host_fd >= 0) {
        return posix_pread_all((int)file->host_fd, dst, length, (uint64_t)offset);
    }
    intptr_t cfd = -1;
    int slot = dvd_fd_cache_acquire(file->dvd, file->entrynum, file->host_path, &cfd);
    if (slot == -2) return VGCM_ERR_IO;
    int32_t res = posix_pread_all((int)cfd, dst, length, (uint64_t)offset);
    dvd_fd_cache_release(file->dvd, slot, cfd);
    return res;
#else
    if (file->host_fd != (intptr_t)-1 && file->host_fd != (intptr_t)0) {
        FILE *fp = (FILE *)file->host_fd;
        vgcm_mutex_lock(file->dvd->io_mtx);
        int32_t res = VGCM_ERR_IO;
        if (host_fseek64(fp, (uint64_t)offset, SEEK_SET)) {
            res = (int32_t)fread(dst, 1, length, fp);
        }
        vgcm_mutex_unlock(file->dvd->io_mtx);
        return res;
    }
    FILE *fp = fopen(file->host_path, "rb");
    if (!fp) return VGCM_ERR_IO;
    int32_t res = VGCM_ERR_IO;
    if (host_fseek64(fp, (uint64_t)offset, SEEK_SET)) {
        res = (int32_t)fread(dst, 1, length, fp);
    }
    fclose(fp);
    return res;
#endif
}

VgcmDvdAsyncReq *vgcm_dvd_read_async(VgcmDvdFile *file, void *dst, uint32_t length, uint32_t offset,
                                     VgcmDvdCallback cb, void *user) {
    if (!file || !file->dvd || !dst) return NULL;
    VgcmDvd *dvd = file->dvd;
    VgcmDvdAsyncReq *req = NULL;

    /* Fast path: claim a pre-allocated slot from the 32-slot pool (0 calloc, 0 CreateSema!) */
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    vgcm_mutex_lock(dvd->q_mtx);
#else
    pthread_mutex_lock(&dvd->wake_mtx);
#endif
    for (uint32_t i = 0; i < VGCM_ASYNC_POOL_SLOTS; ++i) {
        if (!dvd->req_pool[i].in_use) {
            req = &dvd->req_pool[i];
            memset(req, 0, sizeof(*req));
            req->owner     = dvd;
            req->from_pool = true;
            req->in_use    = true;
            req->slot_mask = 1u << i;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
            req->done_sema = -1;
            sceKernelClearEventFlag(dvd->done_evf, ~req->slot_mask);
#else
            dvd->pool_done_bits &= ~req->slot_mask;
#endif
            break;
        }
    }
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    vgcm_mutex_unlock(dvd->q_mtx);
#else
    pthread_mutex_unlock(&dvd->wake_mtx);
#endif

    if (!req) {
        /* Overflow fallback when >32 concurrent async requests are in flight */
        req = (VgcmDvdAsyncReq *)calloc(1, sizeof(VgcmDvdAsyncReq));
        if (!req) return NULL;
        req->owner     = dvd;
        req->from_pool = false;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        req->done_sema = sceKernelCreateSema("vgcm_dvd_done", 0, 0, 1, NULL);
        if (req->done_sema < 0) {
            free(req);
            return NULL;
        }
        req->sema_consumed = false;
#else
        if (pthread_mutex_init(&req->done_mtx, NULL) != 0) {
            free(req);
            return NULL;
        }
        if (pthread_cond_init(&req->done_cond, NULL) != 0) {
            pthread_mutex_destroy(&req->done_mtx);
            free(req);
            return NULL;
        }
        req->done_flag = false;
#endif
    }

    req->file         = *file;
    /* Detach caller's open handle so closing `file` while async is in flight is always safe. */
    req->file.host_fd = (intptr_t)-1;
    req->dst          = dst;
    req->length       = length;
    req->offset       = offset;
    req->cb           = cb;
    req->user         = user;
    req->status       = VGCM_DVD_STATE_BUSY;
    req->result       = 0;

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    vgcm_mutex_lock(dvd->q_mtx);
    if (dvd->q_tail) {
        dvd->q_tail->next = req;
        dvd->q_tail = req;
    } else {
        dvd->q_head = req;
        dvd->q_tail = req;
    }
    vgcm_mutex_unlock(dvd->q_mtx);
    if (dvd->wake_sema >= 0) sceKernelSignalSema(dvd->wake_sema, 1);
#else
    pthread_mutex_lock(&dvd->wake_mtx);
    if (dvd->q_tail) {
        dvd->q_tail->next = req;
        dvd->q_tail = req;
    } else {
        dvd->q_head = req;
        dvd->q_tail = req;
    }
    pthread_cond_signal(&dvd->wake_cond);
    pthread_mutex_unlock(&dvd->wake_mtx);
#endif
    return req;
}

VgcmDvdStatus vgcm_dvd_req_status(const VgcmDvdAsyncReq *req) {
    if (!req) return VGCM_DVD_STATE_ERROR;
    return (VgcmDvdStatus)__atomic_load_n(&req->status, __ATOMIC_ACQUIRE);
}

int32_t vgcm_dvd_req_wait(VgcmDvdAsyncReq *req) {
    if (!req) return VGCM_ERR_INVALID_ARG;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (req->from_pool) {
        if (__atomic_load_n(&req->status, __ATOMIC_ACQUIRE) == VGCM_DVD_STATE_BUSY) {
            sceKernelWaitEventFlag(req->owner->done_evf, req->slot_mask, SCE_EVENT_WAITOR, NULL, NULL);
            (void)__atomic_load_n(&req->status, __ATOMIC_ACQUIRE);
        }
    } else if (!req->sema_consumed) {
        sceKernelWaitSema(req->done_sema, 1, NULL);
        req->sema_consumed = true;
        (void)__atomic_load_n(&req->status, __ATOMIC_ACQUIRE);
    }
#else
    if (__atomic_load_n(&req->status, __ATOMIC_ACQUIRE) == VGCM_DVD_STATE_BUSY) {
        if (req->from_pool) {
            VgcmDvd *dvd = req->owner;
            pthread_mutex_lock(&dvd->wake_mtx);
            while ((dvd->pool_done_bits & req->slot_mask) == 0u) {
                pthread_cond_wait(&dvd->pool_done_cond, &dvd->wake_mtx);
            }
            pthread_mutex_unlock(&dvd->wake_mtx);
        } else {
            pthread_mutex_lock(&req->done_mtx);
            while (!req->done_flag) {
                pthread_cond_wait(&req->done_cond, &req->done_mtx);
            }
            pthread_mutex_unlock(&req->done_mtx);
        }
        (void)__atomic_load_n(&req->status, __ATOMIC_ACQUIRE);
    }
#endif
    return req->result;
}

void vgcm_dvd_req_free(VgcmDvdAsyncReq *req) {
    if (!req) return;
    vgcm_dvd_req_wait(req);
    if (req->from_pool) {
        VgcmDvd *dvd = req->owner;
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
        vgcm_mutex_lock(dvd->q_mtx);
        req->in_use = false;
        vgcm_mutex_unlock(dvd->q_mtx);
#else
        pthread_mutex_lock(&dvd->wake_mtx);
        req->in_use = false;
        pthread_mutex_unlock(&dvd->wake_mtx);
#endif
        return;
    }
#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
    if (req->done_sema >= 0) {
        sceKernelDeleteSema(req->done_sema);
        req->done_sema = -1;
    }
#else
    pthread_cond_destroy(&req->done_cond);
    pthread_mutex_destroy(&req->done_mtx);
#endif
    free(req);
}

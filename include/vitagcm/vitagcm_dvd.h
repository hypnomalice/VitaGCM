/* SPDX-License-Identifier: MIT */
#ifndef VITAGCM_DVD_H
#define VITAGCM_DVD_H

#include "vitagcm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VgcmDiscHeader {
    char     game_id[7];      /* e.g. "GEZE8P" + NUL */
    uint8_t  disc_number;
    uint8_t  disc_version;
    uint8_t  audio_streaming;
    uint8_t  stream_buf_size;
    uint32_t magic;           /* VGCM_DISC_MAGIC_GC or VGCM_DISC_MAGIC_WII */
    char     game_name[65];   /* NUL-terminated disc title */
    uint32_t dol_offset;
    uint32_t fst_offset;
    uint32_t fst_size;
    uint32_t fst_max_size;
} VgcmDiscHeader;

typedef struct VgcmDvdEntry {
    int32_t  entrynum;
    bool     is_dir;
    uint32_t offset;          /* Disc byte offset (ISO mode) or 0 (dir mode) */
    uint32_t length;          /* File size in bytes (or next sibling entrynum for dirs) */
    char     path[256];       /* Normalized path starting with '/' */
} VgcmDvdEntry;

typedef enum VgcmDvdStatus {
    VGCM_DVD_STATE_IDLE     = 0,
    VGCM_DVD_STATE_BUSY     = 1,
    VGCM_DVD_STATE_DONE     = 2,
    VGCM_DVD_STATE_ERROR    = -1,
    VGCM_DVD_STATE_CANCELED = -2,
} VgcmDvdStatus;

typedef struct VgcmDvd VgcmDvd;

typedef struct VgcmDvdFile {
    VgcmDvd *dvd;
    int32_t  entrynum;
    uint32_t offset;
    uint32_t length;
    char     host_path[512];  /* Used in directory mount mode */
    intptr_t host_fd;         /* Open file handle in directory mode (-1 if none) */
} VgcmDvdFile;

typedef struct VgcmDvdAsyncReq VgcmDvdAsyncReq;
typedef void (*VgcmDvdCallback)(int32_t bytes_read, VgcmDvdFile *file, void *user);

/** Mount a raw uncompressed GameCube `.iso` or `.gcm` disc image (parses header + FST). */
VgcmDvd *vgcm_dvd_mount_iso(const char *iso_path, VgcmResult *out_err);

/** Mount an extracted GameCube root directory (transparently emulates DVD entrynums + FST). */
VgcmDvd *vgcm_dvd_mount_dir(const char *root_dir, VgcmResult *out_err);

/** Unmount DVD and stop the background async reader thread cleanly. */
void vgcm_dvd_unmount(VgcmDvd *dvd);

/** Query parsed disc header (valid for ISO mounts; zeroed/synthetic for dir mounts). */
const VgcmDiscHeader *vgcm_dvd_get_header(const VgcmDvd *dvd);

/** Total number of entries in the mounted FST. */
uint32_t vgcm_dvd_entry_count(const VgcmDvd *dvd);

/** Inspect an FST entry by entrynum. */
VgcmResult vgcm_dvd_stat_entry(const VgcmDvd *dvd, int32_t entrynum, VgcmDvdEntry *out_entry);

/** Resolve a GameCube path (case-insensitive, leading `/` optional) to its entrynum, or -1 if missing. */
int32_t vgcm_dvd_convert_path_to_entrynum(const VgcmDvd *dvd, const char *path);

/** Open a file by path (`DVDOpen`) or by entrynum (`DVDFastOpen`). */
VgcmResult vgcm_dvd_open(VgcmDvd *dvd, const char *path, VgcmDvdFile *out_file);
VgcmResult vgcm_dvd_fast_open(VgcmDvd *dvd, int32_t entrynum, VgcmDvdFile *out_file);
void       vgcm_dvd_close(VgcmDvdFile *file);

/** Synchronous read (`DVDReadPrio`). Returns bytes read (>= 0) or negative `VgcmResult`. */
int32_t vgcm_dvd_read_sync(VgcmDvdFile *file, void *dst, uint32_t length, uint32_t offset);

/** Raw disc read at absolute ISO byte offset (e.g. DOL executable or opening.bnr). */
int32_t vgcm_dvd_read_raw(VgcmDvd *dvd, void *dst, uint32_t length, uint64_t disc_offset);

/** Enqueue an asynchronous background read (`DVDReadAsyncPrio`). Caller frees handle with `vgcm_dvd_req_free`. */
VgcmDvdAsyncReq *vgcm_dvd_read_async(VgcmDvdFile *file, void *dst, uint32_t length, uint32_t offset,
                                     VgcmDvdCallback cb, void *user);

/** Poll status, wait for completion, and free an async read request. */
VgcmDvdStatus vgcm_dvd_req_status(const VgcmDvdAsyncReq *req);
int32_t       vgcm_dvd_req_wait(VgcmDvdAsyncReq *req);
void          vgcm_dvd_req_free(VgcmDvdAsyncReq *req);

#ifdef __cplusplus
}
#endif

#endif /* VITAGCM_DVD_H */

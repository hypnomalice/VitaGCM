/* SPDX-License-Identifier: MIT */
#ifndef VITAGCM_OS_H
#define VITAGCM_OS_H

#include "vitagcm_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Return monotonic timebase ticks at the GameCube 40.5 MHz timer clock. */
uint64_t vgcm_os_get_time(void);

/** Return low 32 bits of the 40.5 MHz GameCube timer clock (OSGetTick). */
uint32_t vgcm_os_get_tick(void);

/** Return monotonic microseconds since VitaGCM boot. */
uint64_t vgcm_os_get_usec(void);

static inline uint64_t vgcm_os_ticks_to_usec(uint64_t ticks) {
    uint64_t q = ticks / VGCM_OS_TIMER_CLOCK_HZ;
    uint64_t r = ticks % VGCM_OS_TIMER_CLOCK_HZ;
    return q * 1000000ull + (r * 1000000ull) / VGCM_OS_TIMER_CLOCK_HZ;
}

static inline uint64_t vgcm_os_ticks_to_msec(uint64_t ticks) {
    uint64_t q = ticks / VGCM_OS_TIMER_CLOCK_HZ;
    uint64_t r = ticks % VGCM_OS_TIMER_CLOCK_HZ;
    return q * 1000ull + (r * 1000ull) / VGCM_OS_TIMER_CLOCK_HZ;
}

static inline uint64_t vgcm_os_usec_to_ticks(uint64_t usec) {
    uint64_t q = usec / 1000000ull;
    uint64_t r = usec % 1000000ull;
    return q * VGCM_OS_TIMER_CLOCK_HZ + (r * VGCM_OS_TIMER_CLOCK_HZ) / 1000000ull;
}

/** Sleep the calling thread for `usec` microseconds. */
void vgcm_os_sleep_us(uint32_t usec);

/* Opaque lightweight mutex and thread handles (SceKernel on Vita, pthread on host). */
typedef struct VgcmMutex VgcmMutex;
typedef struct VgcmThread VgcmThread;
typedef void (*VgcmThreadFn)(void *user);

VgcmMutex *vgcm_mutex_create(const char *name);
void       vgcm_mutex_destroy(VgcmMutex *mtx);
void       vgcm_mutex_lock(VgcmMutex *mtx);
void       vgcm_mutex_unlock(VgcmMutex *mtx);

/** Spawn a worker thread (`stack_bytes == 0` uses 64 KiB; `priority == 0` uses default). */
VgcmThread *vgcm_thread_create(const char *name, VgcmThreadFn fn, void *user,
                               uint32_t stack_bytes, int priority);
void        vgcm_thread_join_and_destroy(VgcmThread *thr);

#ifdef __cplusplus
}
#endif

#endif /* VITAGCM_OS_H */

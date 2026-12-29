/* SPDX-License-Identifier: MIT */
#if defined(VITAGCM_HOST_ONLY) || !defined(__vita__)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include <vitagcm/vitagcm_os.h>
#include <stdlib.h>
#include <string.h>

#if defined(__vita__) && !defined(VITAGCM_HOST_ONLY)
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

static uint64_t g_boot_usec = 0;

uint64_t vgcm_os_get_usec(void) {
    uint64_t now = sceKernelGetProcessTimeWide();
    if (g_boot_usec == 0) g_boot_usec = now;
    return now - g_boot_usec;
}

void vgcm_os_sleep_us(uint32_t usec) {
    sceKernelDelayThread(usec);
}

struct VgcmMutex {
    SceKernelLwMutexWork work;
};

VgcmMutex *vgcm_mutex_create(const char *name) {
    VgcmMutex *m = (VgcmMutex *)calloc(1, sizeof(VgcmMutex));
    if (!m) return NULL;
    if (sceKernelCreateLwMutex(&m->work, name ? name : "vgcm_mtx", 0, 0, NULL) < 0) {
        free(m);
        return NULL;
    }
    return m;
}

void vgcm_mutex_destroy(VgcmMutex *mtx) {
    if (!mtx) return;
    sceKernelDeleteLwMutex(&mtx->work);
    free(mtx);
}

void vgcm_mutex_lock(VgcmMutex *mtx) {
    if (mtx) sceKernelLockLwMutex(&mtx->work, 1, NULL);
}

void vgcm_mutex_unlock(VgcmMutex *mtx) {
    if (mtx) sceKernelUnlockLwMutex(&mtx->work, 1);
}

struct VgcmThread {
    SceUID       uid;
    VgcmThreadFn fn;
    void        *user;
};

static int vgcm_vita_thread_trampoline(SceSize args, void *argp) {
    (void)args;
    VgcmThread *t = *(VgcmThread **)argp;
    if (t && t->fn) t->fn(t->user);
    return 0;
}

VgcmThread *vgcm_thread_create(const char *name, VgcmThreadFn fn, void *user,
                               uint32_t stack_bytes, int priority) {
    if (!fn) return NULL;
    VgcmThread *t = (VgcmThread *)calloc(1, sizeof(VgcmThread));
    if (!t) return NULL;
    t->fn = fn;
    t->user = user;
    int prio = priority > 0 ? priority : 0x10000100;
    int stack = (int)(stack_bytes ? stack_bytes : 65536u);
    /* Pin background helper threads to Core 2 (0x40000) to avoid contending with Core 0 */
    t->uid = sceKernelCreateThread(name ? name : "vgcm_thr",
                                   vgcm_vita_thread_trampoline,
                                   prio, stack, 0, 0x40000, NULL);
    if (t->uid < 0) {
        free(t);
        return NULL;
    }
    VgcmThread *self_ptr = t;
    if (sceKernelStartThread(t->uid, sizeof(self_ptr), &self_ptr) < 0) {
        sceKernelDeleteThread(t->uid);
        free(t);
        return NULL;
    }
    return t;
}

void vgcm_thread_join_and_destroy(VgcmThread *thr) {
    if (!thr) return;
    sceKernelWaitThreadEnd(thr->uid, NULL, NULL);
    sceKernelDeleteThread(thr->uid);
    free(thr);
}

#else /* Host POSIX fallback */

#include <pthread.h>
#include <time.h>

static uint64_t g_boot_usec = 0;

static uint64_t host_now_usec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

uint64_t vgcm_os_get_usec(void) {
    uint64_t now = host_now_usec();
    if (g_boot_usec == 0) g_boot_usec = now;
    return now - g_boot_usec;
}

void vgcm_os_sleep_us(uint32_t usec) {
    struct timespec ts;
    ts.tv_sec = (time_t)(usec / 1000000u);
    ts.tv_nsec = (long)(usec % 1000000u) * 1000l;
    nanosleep(&ts, NULL);
}

struct VgcmMutex {
    pthread_mutex_t mtx;
};

VgcmMutex *vgcm_mutex_create(const char *name) {
    (void)name;
    VgcmMutex *m = (VgcmMutex *)calloc(1, sizeof(VgcmMutex));
    if (!m) return NULL;
    if (pthread_mutex_init(&m->mtx, NULL) != 0) {
        free(m);
        return NULL;
    }
    return m;
}

void vgcm_mutex_destroy(VgcmMutex *mtx) {
    if (!mtx) return;
    pthread_mutex_destroy(&mtx->mtx);
    free(mtx);
}

void vgcm_mutex_lock(VgcmMutex *mtx) {
    if (mtx) pthread_mutex_lock(&mtx->mtx);
}

void vgcm_mutex_unlock(VgcmMutex *mtx) {
    if (mtx) pthread_mutex_unlock(&mtx->mtx);
}

struct VgcmThread {
    pthread_t    tid;
    VgcmThreadFn fn;
    void        *user;
};

static void *vgcm_host_thread_trampoline(void *arg) {
    VgcmThread *t = (VgcmThread *)arg;
    if (t && t->fn) t->fn(t->user);
    return NULL;
}

VgcmThread *vgcm_thread_create(const char *name, VgcmThreadFn fn, void *user,
                               uint32_t stack_bytes, int priority) {
    (void)name;
    (void)stack_bytes;
    (void)priority;
    if (!fn) return NULL;
    VgcmThread *t = (VgcmThread *)calloc(1, sizeof(VgcmThread));
    if (!t) return NULL;
    t->fn = fn;
    t->user = user;
    if (pthread_create(&t->tid, NULL, vgcm_host_thread_trampoline, t) != 0) {
        free(t);
        return NULL;
    }
    return t;
}

void vgcm_thread_join_and_destroy(VgcmThread *thr) {
    if (!thr) return;
    pthread_join(thr->tid, NULL);
    free(thr);
}

#endif

uint64_t vgcm_os_get_time(void) {
    return vgcm_os_usec_to_ticks(vgcm_os_get_usec());
}

uint32_t vgcm_os_get_tick(void) {
    return (uint32_t)vgcm_os_get_time();
}

/*
 * Core of the GPU forwarding, shared by the EGL and GLES libraries. Takes
 * the place of the SGX driver's libIMGegl.so, which they also have in common.
 */

#include "gpu.h"
#include "sys.h"

int pthread_mutex_lock(void *mutex);
int pthread_mutex_unlock(void *mutex);

#ifdef ANDROID
int pthread_key_create(unsigned int *key, void (*destructor)(void *));
void *pthread_getspecific(unsigned int key);
int pthread_setspecific(unsigned int key, const void *value);

static unsigned int thread_key;

__attribute__((constructor)) static void create_key(void)
{
    pthread_key_create(&thread_key, free);
}

GpuThread *gpu_get_thread(void)
{
    GpuThread *t = pthread_getspecific(thread_key);

    if (!t) {
        t = calloc(1, sizeof(*t));
        pthread_setspecific(thread_key, t);
    }
    return t;
}
#else
__thread GpuThread gpu_thread;
#endif

void (*gpu_finish_hook)(void);

/*
 * Have Linux load a page that is not mapped yet, so that the host can read
 * it. Returns zero if there is no memory. The system call only serves to read
 * from the address, without a signal if that fails, as it is told to do
 * something that does not exist.
 */
static int load_page(unsigned int address)
{
    return SYS(rt_sigprocmask, -1, address & ~7, 0, 8, 0) != -14 /* EFAULT */;
}

void gpu_call(GpuCall *call)
{
    /*
     * Programs leave vertex arrays enabled that nothing uses, and which may
     * be shorter than what is drawn. The host reads zeros from these on.
     */
    unsigned int missing[8];
    int count = 0;

    call->ctx = gpu_thread.context;
    call->status = 0;
    for (;;) {
        asm volatile("mcr p7, 0, %0, c0, c0, 0" : : "r"(call) : "memory");
        if (call->status != GPU_FAULT) {
            return;
        }
        if (!load_page(call->ret)) {
            if (count == 8) {
                return;
            }
            missing[count++] = call->ret;
        }
        call->status = count;
        call->ret = (unsigned long)missing;
    }
}

/* Large enough for both C libraries, and unlocked when zero */
static long mutex[8];

void gpu_lock(void)
{
    pthread_mutex_lock(mutex);
}

void gpu_unlock(void)
{
    pthread_mutex_unlock(mutex);
}

int gpu_getpid(void)
{
    return SYS(getpid, 0, 0, 0, 0, 0);
}

int gpu_process_exists(int pid)
{
    return SYS(kill, pid, 0, 0, 0, 0) != -3 /* ESRCH */;
}

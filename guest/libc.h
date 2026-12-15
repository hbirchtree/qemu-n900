/*
 * Declarations of the few libc functions the guest libraries use.
 *
 * They run against Maemo's glibc 2.5. The headers of current toolchains
 * redirect some functions to variants it does not have, so avoid them.
 */

#ifndef N900_GUEST_LIBC_H
#define N900_GUEST_LIBC_H

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

void *malloc(size_t size);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t size);
void free(void *p);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strcpy(char *dst, const char *src);
char *getenv(const char *name);
int open(const char *path, int flags, ...);
int close(int fd);
int ioctl(int fd, unsigned long request, ...);
void *mmap(void *addr, size_t len, int prot, int flags, int fd, long offset);
int munmap(void *addr, size_t len);
int shmget(int key, size_t size, int flags);
void *shmat(int id, const void *addr, int flags);
int shmdt(const void *addr);
int shmctl(int id, int cmd, void *buf);
int dprintf(int fd, const char *fmt, ...);

#define O_RDWR          2
#define PROT_READ       1
#define PROT_WRITE      2
#define MAP_SHARED      1
#define MAP_FAILED      ((void *)-1)
#define SHM_RDONLY      010000
#define IPC_PRIVATE     0
#define IPC_CREAT       01000
#define IPC_RMID        0

#endif

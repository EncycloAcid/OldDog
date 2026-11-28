// SPDX-License-Identifier: Apache-2.0
// The few bionic declarations the tests need (no NDK required). Android's
// armeabi-v7a ABI is "softfp": floats travel in core registers.
#pragma once

typedef unsigned int size_t;
typedef long time_t;

int printf(const char*, ...);
int snprintf(char*, size_t, const char*, ...);
int puts(const char*);
int fflush(void*);
void* malloc(size_t);
void* calloc(size_t, size_t);
void* realloc(void*, size_t);
void free(void*);
void qsort(void*, size_t, size_t, int (*)(const void*, const void*));
double strtod(const char*, char**);
long strtol(const char*, char**, int);
char* getenv(const char*);
size_t strlen(const char*);
int strcmp(const char*, const char*);
char* strdup(const char*);
void* memset(void*, int, size_t);
void* memcpy(void*, const void*, size_t);
time_t time(time_t*);
int atexit(void (*)(void));
void exit(int);

double sin(double);
double sqrt(double);
double pow(double, double);
float sinf(float);
float floorf(float);

// 32-bit bionic: RTLD_NOW is 0, RTLD_LAZY 1, RTLD_GLOBAL 2.
#define RTLD_NOW 0
#define RTLD_GLOBAL 2
void* dlopen(const char*, int);
void* dlsym(void*, const char*);
int dlclose(void*);
char* dlerror(void);

// pthreads (32-bit bionic layouts)
typedef long pthread_t;
typedef struct { int __private[1]; } pthread_mutex_t;
typedef struct { int __private[1]; } pthread_cond_t;
typedef int pthread_key_t;
#define PTHREAD_MUTEX_INITIALIZER {{0}}
#define PTHREAD_COND_INITIALIZER {{0}}
int pthread_create(pthread_t*, const void* attr, void* (*)(void*), void*);
int pthread_join(pthread_t, void**);
int pthread_detach(pthread_t);
pthread_t pthread_self(void);
int pthread_mutex_lock(pthread_mutex_t*);
int pthread_mutex_unlock(pthread_mutex_t*);
int pthread_cond_wait(pthread_cond_t*, pthread_mutex_t*);
int pthread_cond_signal(pthread_cond_t*);
int pthread_cond_broadcast(pthread_cond_t*);
int pthread_key_create(pthread_key_t*, void (*)(void*));
int pthread_setspecific(pthread_key_t, const void*);
void* pthread_getspecific(pthread_key_t);
int pthread_kill(pthread_t, int);
int gettid(void);
int usleep(unsigned);
int sched_yield(void);
typedef void (*sighandler_t)(int);
sighandler_t signal(int, sighandler_t);
#define SIGUSR1 10

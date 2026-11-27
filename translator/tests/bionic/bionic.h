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

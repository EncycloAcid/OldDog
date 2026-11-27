// SPDX-License-Identifier: Apache-2.0
// Minimal stand-in for the NDK's crtbegin_dynamic.o: hand the kernel's
// initial stack to bionic's __libc_init, which runs constructors and main.
typedef struct {
  void (**preinit_array)(void);
  void (**init_array)(void);
  void (**fini_array)(void);
} structors_array_t;

extern int main(int, char**, char**);
extern void __libc_init(void* raw_args, void (*onexit)(void), int (*slingshot)(int, char**, char**),
                        const structors_array_t* structors) __attribute__((noreturn));

// The dynamic linker runs DT_INIT_ARRAY itself; __libc_init only needs
// terminated (empty) arrays here. Each starts with the -1 marker it skips.
static void (*preinit[])(void) = {(void (*)(void))-1, 0};
static void (*init[])(void) = {(void (*)(void))-1, 0};
static void (*fini[])(void) = {(void (*)(void))-1, 0};

// What the NDK's crtbegin adds so atexit() handlers belong to this module.
extern int __cxa_atexit(void (*)(void*), void*, void*);
__attribute__((visibility("hidden"))) void* __dso_handle = &__dso_handle;
__attribute__((visibility("hidden"))) int atexit(void (*fn)(void)) {
  return __cxa_atexit((void (*)(void*))fn, 0, &__dso_handle);
}

__attribute__((used, visibility("hidden"))) void _start_c(void* raw_args) {
  structors_array_t s = {preinit, init, fini};
  __libc_init(raw_args, 0, main, &s);
}

__asm__(".text\n.syntax unified\n.global _start\n.type _start, %function\n"
#ifdef __thumb__
        ".thumb\n.thumb_func\n"
#endif
        "_start:\n  mov r0, sp\n  b _start_c\n");

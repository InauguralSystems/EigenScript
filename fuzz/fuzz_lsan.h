/* LeakSanitizer switches for fuzz targets that keep process-lifetime state
 * (fuzz_eigenscript.c, fuzz_http.c): allocations made while LSan is disabled
 * are never reported. gcc names ASan with __SANITIZE_ADDRESS__, clang with
 * __has_feature; either must reach the disable (#1734). */
#ifndef FUZZ_LSAN_H
#define FUZZ_LSAN_H
#if defined(__SANITIZE_ADDRESS__)
#  define FUZZ_HAVE_LSAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define FUZZ_HAVE_LSAN 1
#  endif
#endif
#ifdef FUZZ_HAVE_LSAN
#  include <sanitizer/lsan_interface.h>
#  define FUZZ_LSAN_DISABLE() __lsan_disable()
#  define FUZZ_LSAN_ENABLE()  __lsan_enable()
#else
#  define FUZZ_LSAN_DISABLE() ((void)0)
#  define FUZZ_LSAN_ENABLE()  ((void)0)
#endif
#endif

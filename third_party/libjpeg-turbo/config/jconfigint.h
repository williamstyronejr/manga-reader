// The same for jconfigint.h.in. Included with BITS_IN_JSAMPLE set to 8, 12 or 16.
#include <stdint.h>

#define BUILD "manga-reader"
#define PACKAGE_NAME "libjpeg-turbo"
#define VERSION "3.2.2"
#undef inline

#if defined(_MSC_VER)
#define HIDDEN
#define INLINE __forceinline
#define THREAD_LOCAL __declspec(thread)
#define HAVE_INTRIN_H 1
#define FALLTHROUGH
#else
#define HIDDEN __attribute__((visibility("hidden")))
#define INLINE __inline__ __attribute__((always_inline))
#define THREAD_LOCAL __thread
#define FALLTHROUGH __attribute__((fallthrough));
#endif

#if UINTPTR_MAX > 0xFFFFFFFFu
#define SIZEOF_SIZE_T 8
#else
#define SIZEOF_SIZE_T 4
#endif
#if defined(_MSC_VER) && SIZEOF_SIZE_T == 8
#define HAVE_BITSCANFORWARD64
#elif defined(_MSC_VER)
#define HAVE_BITSCANFORWARD
#elif defined(__SIZEOF_LONG__) && __SIZEOF_LONG__ == SIZEOF_SIZE_T
#define HAVE_BUILTIN_CTZL
#endif

#ifndef BITS_IN_JSAMPLE
#define BITS_IN_JSAMPLE 8
#endif

#undef C_ARITH_CODING_SUPPORTED
#undef D_ARITH_CODING_SUPPORTED
#undef WITH_SIMD
#if BITS_IN_JSAMPLE == 8
#define D_ARITH_CODING_SUPPORTED 1
#ifdef JPEG_SIMD // X86_64 or ARM64, see CMakeLists.txt
#define WITH_SIMD 1
#define SIMD_ARCHITECTURE JPEG_SIMD
#endif
#endif

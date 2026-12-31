// How this app builds libjpeg-turbo, for all systems. Stands in for the file that its own
// build system would make from jconfig.h.in.
#define JPEG_LIB_VERSION 62
#define LIBJPEG_TURBO_VERSION 3.2.2
#define LIBJPEG_TURBO_VERSION_NUMBER 3002002
#define D_ARITH_CODING_SUPPORTED 1
#define MEM_SRCDST_SUPPORTED 1
#ifdef JPEG_SIMD
#define WITH_SIMD 1
#endif
#ifndef BITS_IN_JSAMPLE // some files are compiled once for each depth
#define BITS_IN_JSAMPLE 8
#endif

#ifdef _WIN32
// The same types as in the headers of Windows.
#ifndef __RPCNDR_H__
typedef unsigned char boolean;
#endif
#define HAVE_BOOLEAN
#if !(defined(_BASETSD_H_) || defined(_BASETSD_H))
typedef short INT16;
typedef signed int INT32;
#endif
#define XMD_H
#endif

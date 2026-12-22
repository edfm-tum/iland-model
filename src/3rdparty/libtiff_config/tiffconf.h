#ifndef _TIFFCONF_
#define _TIFFCONF_

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

/* C99 fixed-size integer types */
#define TIFF_INT8_T int8_t
#define TIFF_UINT8_T uint8_t
#define TIFF_INT16_T int16_t
#define TIFF_UINT16_T uint16_t
#define TIFF_INT32_T int32_t
#define TIFF_UINT32_T uint32_t
#define TIFF_INT64_T int64_t
#define TIFF_UINT64_T uint64_t

/* Signed size type */
#if defined(_WIN64) || defined(__LP64__) || defined(__x86_64__) || defined(__aarch64__) || defined(__ppc64__)
#  define TIFF_SSIZE_T int64_t
#else
#  define TIFF_SSIZE_T int32_t
#endif

/* Native IEEE floating point support */
#define HAVE_IEEEFP 1

/* Compatibility fill order macro */
#define HOST_FILLORDER FILLORDER_LSB2MSB

/* Native CPU byte order */
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#  define HOST_BIGENDIAN 1
#else
#  define HOST_BIGENDIAN 0
#endif

/* Win32 native file I/O (must match tif_win32.c for TIFFOpenW/TIFFOpenWExt) */
#if defined(_WIN32) && !defined(__CYGWIN__)
#  define USE_WIN32_FILEIO 1
#endif

/* Minimal codec configuration: Uncompressed (DumpMode), LZW, PackBits, and Deflate/ZIP (via static zlib) */
#define LZW_SUPPORT 1
#define PACKBITS_SUPPORT 1
#define ZIP_SUPPORT 1

/* Standard TIFF structural features */
#define STRIPCHOP_DEFAULT TIFF_STRIPCHOP
#define SUBIFD_SUPPORT 1
#define DEFAULT_EXTRASAMPLE_AS_ALPHA 1

/* Legacy compatibility defines expected by tiff.h / libtiff */
#define COLORIMETRY_SUPPORT
#define YCBCR_SUPPORT
#define CMYK_SUPPORT
#define ICC_SUPPORT
#define PHOTOSHOP_SUPPORT
#define IPTC_SUPPORT

#endif /* _TIFFCONF_ */

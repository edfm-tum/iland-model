#ifndef _TIF_CONFIG_
#define _TIF_CONFIG_

#include "tiffconf.h"

#define HAVE_ASSERT_H 1
#define HAVE_DECL_OPTARG 0
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_SNPRINTF 1
#define HAVE_STDINT_H 1
#define HAVE_SYS_TYPES_H 1

#define LIBJPEG_12_PATH ""

#define PACKAGE "tiff"
#define PACKAGE_BUGREPORT "tiff@lists.osgeo.org"
#define PACKAGE_NAME "LibTIFF Software"
#define PACKAGE_TARNAME "tiff"
#define PACKAGE_URL ""

#if defined(_WIN64) || defined(__LP64__) || defined(__x86_64__) || defined(__aarch64__) || defined(__ppc64__)
#  define SIZEOF_SIZE_T 8
#else
#  define SIZEOF_SIZE_T 4
#endif

#define STRIP_SIZE_DEFAULT 8192
#define TIFF_MAX_DIR_COUNT 1048576

#if HOST_BIGENDIAN
#  define WORDS_BIGENDIAN 1
#else
#  define WORDS_BIGENDIAN 0
#endif

#ifdef _WIN32
#  define HAVE_IO_H 1
#  define HAVE_SETMODE 1
#  ifndef _CRT_SECURE_NO_WARNINGS
#    define _CRT_SECURE_NO_WARNINGS 1
#  endif
#  ifndef _CRT_NONSTDC_NO_WARNINGS
#    define _CRT_NONSTDC_NO_WARNINGS 1
#  endif
#  ifndef _CRT_SECURE_NO_DEPRECATE
#    define _CRT_SECURE_NO_DEPRECATE 1
#  endif
#  ifndef _CRT_NONSTDC_NO_DEPRECATE
#    define _CRT_NONSTDC_NO_DEPRECATE 1
#  endif
#else
#  define HAVE_FSEEKO 1
#  define HAVE_GETOPT 1
#  define HAVE_MMAP 1
#  define HAVE_STRINGS_H 1
#  define HAVE_SYS_TIME_H 1
#  define HAVE_UNISTD_H 1
#endif

#if !defined(__MINGW32__)
#  define TIFF_SIZE_FORMAT "zu"
#endif
#if SIZEOF_SIZE_T == 8
#  define TIFF_SSIZE_FORMAT PRId64
#  if defined(__MINGW32__)
#    define TIFF_SIZE_FORMAT PRIu64
#  endif
#elif SIZEOF_SIZE_T == 4
#  define TIFF_SSIZE_FORMAT PRId32
#  if defined(__MINGW32__)
#    define TIFF_SIZE_FORMAT PRIu32
#  endif
#else
#  error "Unsupported size_t size"
#endif

#endif /* _TIF_CONFIG_ */

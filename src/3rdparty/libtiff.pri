# Pure-qmake static build of libtiff + zlib (no CMake, no runtime DLLs/dylibs)

INCLUDEPATH += \
    $$PWD/libtiff_config \
    $$PWD/libtiff/libtiff \
    $$PWD/zlib

# Prefix all static zlib symbols (z_deflate, z_inflate, ...) in C translation units
# so they cannot collide with Qt6Core's dynamic libz.so.1 on Linux/macOS.
QMAKE_CFLAGS += -DZ_PREFIX

unix {
    QMAKE_CFLAGS += -DHAVE_UNISTD_H -DHAVE_STDARG_H -D_FILE_OFFSET_BITS=64
    QMAKE_CFLAGS += -Wno-unused-parameter -Wno-sign-compare
    macx: QMAKE_CFLAGS += -Wno-deprecated-non-prototype
}

win32 {
    DEFINES += USE_WIN32_FILEIO
    *msvc* {
        QMAKE_CFLAGS += -D_CRT_SECURE_NO_WARNINGS -D_CRT_NONSTDC_NO_WARNINGS -D_CRT_SECURE_NO_DEPRECATE -D_CRT_NONSTDC_NO_DEPRECATE -wd4996 -wd4244 -wd4267
    } else {
        QMAKE_CFLAGS += -D_FILE_OFFSET_BITS=64 -Wno-unused-parameter -Wno-sign-compare
    }
}

# Core zlib sources (in-memory deflate/inflate)
SOURCES += \
    $$PWD/zlib/adler32.c \
    $$PWD/zlib/compress.c \
    $$PWD/zlib/crc32.c \
    $$PWD/zlib/deflate.c \
    $$PWD/zlib/infback.c \
    $$PWD/zlib/inffast.c \
    $$PWD/zlib/inflate.c \
    $$PWD/zlib/inftrees.c \
    $$PWD/zlib/trees.c \
    $$PWD/zlib/uncompr.c \
    $$PWD/zlib/zutil.c

# Core libtiff sources (uncompressed, LZW, PackBits, Deflate/ZIP + predictors)
SOURCES += \
    $$PWD/libtiff/libtiff/tif_aux.c \
    $$PWD/libtiff/libtiff/tif_close.c \
    $$PWD/libtiff/libtiff/tif_codec.c \
    $$PWD/libtiff/libtiff/tif_color.c \
    $$PWD/libtiff/libtiff/tif_compress.c \
    $$PWD/libtiff/libtiff/tif_dir.c \
    $$PWD/libtiff/libtiff/tif_dirinfo.c \
    $$PWD/libtiff/libtiff/tif_dirread.c \
    $$PWD/libtiff/libtiff/tif_dirwrite.c \
    $$PWD/libtiff/libtiff/tif_dumpmode.c \
    $$PWD/libtiff/libtiff/tif_error.c \
    $$PWD/libtiff/libtiff/tif_extension.c \
    $$PWD/libtiff/libtiff/tif_flush.c \
    $$PWD/libtiff/libtiff/tif_getimage.c \
    $$PWD/libtiff/libtiff/tif_hash_set.c \
    $$PWD/libtiff/libtiff/tif_lzw.c \
    $$PWD/libtiff/libtiff/tif_open.c \
    $$PWD/libtiff/libtiff/tif_packbits.c \
    $$PWD/libtiff/libtiff/tif_predict.c \
    $$PWD/libtiff/libtiff/tif_print.c \
    $$PWD/libtiff/libtiff/tif_read.c \
    $$PWD/libtiff/libtiff/tif_strip.c \
    $$PWD/libtiff/libtiff/tif_swab.c \
    $$PWD/libtiff/libtiff/tif_tile.c \
    $$PWD/libtiff/libtiff/tif_version.c \
    $$PWD/libtiff/libtiff/tif_warning.c \
    $$PWD/libtiff/libtiff/tif_write.c \
    $$PWD/libtiff/libtiff/tif_zip.c

unix: SOURCES += $$PWD/libtiff/libtiff/tif_unix.c
win32: SOURCES += $$PWD/libtiff/libtiff/tif_win32.c

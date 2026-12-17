/* jconfig.h for sys-host (ours, not upstream; IJG libjpeg 8c is configured by this file): an ANSI C99 build,
 * boolean as one byte (the SDK build the image rows match: its decompress struct has one-byte booleans), no getenv,
 * every external symbol renamed sh_jpeg_* (sh_jprefix.h) so this copy never meets a system libjpeg. */
#define HAVE_PROTOTYPES
#define HAVE_UNSIGNED_CHAR
#define HAVE_UNSIGNED_SHORT
#undef CHAR_IS_UNSIGNED
#define HAVE_STDDEF_H
#define HAVE_STDLIB_H
#undef NEED_BSD_STRINGS
#undef NEED_SYS_TYPES_H
#undef NEED_FAR_POINTERS
#undef NEED_SHORT_EXTERNAL_NAMES
#undef INCOMPLETE_TYPES_BROKEN
typedef unsigned char boolean;
#define HAVE_BOOLEAN
#define NO_GETENV
/* INT32 as a 32-bit int (upstream: long, 8 bytes on LP64): the SDK build allocates its tables with 4-byte INT32 */
#define XMD_H
typedef short INT16;
typedef int INT32;
#ifdef JPEG_INTERNALS
#undef RIGHT_SHIFT_IS_UNSIGNED
/* the memory backend (src/sdk/image_jmem.c) has no backing store: backing_store_info keeps only its three methods
 * (jmemsys.h), as in the SDK build, whose virtual-array control blocks have that size (same pool use, fndiff 12-11) */
#define SH_NO_BACKING_STORE
#endif
#include "sh_jprefix.h"

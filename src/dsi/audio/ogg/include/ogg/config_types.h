#ifndef __CONFIG_TYPES_H__
#define __CONFIG_TYPES_H__

/* What libogg's configure would generate for the DSi's arm-none-eabi
 * toolchain (see os_types.h, which includes this on every platform it does
 * not special-case). Hand-written because this tree is built by
 * src/dsi/Makefile.game, not by libogg's autotools. */
#include <stdint.h>

typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;

#endif

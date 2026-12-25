#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// memcpy(dst, src, n) for buffers whose addresses differ in their low two
// bits. The library's memcpy copies those a byte (or a halfword) at a time,
// four instructions each: the chunk save's arrays land in its NBT buffer at
// odd offsets behind their tag headers, and zlib copies its input into a
// window at whatever offset the stream has reached, ~55 KB each per chunk
// saved. This stores whole words, each built from two aligned source words
// with shifts. Same-alignment and short copies go to memcpy itself.
// The buffers must not overlap.
void dsiCopyBytes(void *dst, const void *src, size_t n);

#ifdef __cplusplus
}
#endif

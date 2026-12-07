#pragma once
#include <stdint.h>

// Storage buffer lengths from push constants (spirv_ssbo_len.c). The push constant block holds one uint per binding
// of set 0, the byte range the descriptor binds; the runtime pushes it at each dispatch (vk_exec_draw.c
// bind_resources, VkPipeInfo.ssbo_len).
enum { SPIRV_SSBO_LEN_SLOTS = 32, SPIRV_SSBO_LEN_BYTES = 4 * SPIRV_SSBO_LEN_SLOTS };

// A copy of module w (n words) whose every OpArrayLength of a storage buffer reads the bound range of the buffer's
// binding from the push constant block instead of the driver's buffer size table. NULL when the module has no
// OpArrayLength, already declares push constants, or has a shape the rewrite does not know (a length taken through
// an access chain, a binding past the block); the caller then keeps the module as it is. *n_lengths: lengths
// rewritten.
uint32_t *spirv_ssbo_len(const uint32_t *w, uint64_t n, uint64_t *out_n, unsigned *n_lengths);

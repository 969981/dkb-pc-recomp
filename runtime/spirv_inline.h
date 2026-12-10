#pragma once
#include <stdint.h>

// A copy of module w (n words) with the calls to its trivial functions inlined (spirv_inline.c, DKB_SPIRV_INLINE=1):
// a function of one block, no local variables, at most 64 instructions of the kinds the pass knows, returning a value
// that is not a pointer or nothing. Each call becomes the callee's instructions under new ids and an OpCopyObject of
// the returned value into the call's own result id; the decorations of the callee's results (NoContraction,
// RelaxedPrecision) go to the new ids. The callees stay in the module, unused. NULL when nothing was inlined; the caller
// then keeps the module as it is. *n_calls: calls inlined.
uint32_t *spirv_inline(const uint32_t *w, uint64_t n, uint64_t *out_n, unsigned *n_calls);

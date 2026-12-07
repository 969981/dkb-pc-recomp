#pragma once
#include <stdint.h>

// A copy of module w (n words) whose 32-bit float scalar OpFMul a b and OpFAdd a b that carry NoContraction become
// GLSL.std.450 Fma(a, b, -0.0) and Fma(1.0, a, b) (spirv_precise_fma.c). NULL when the module has none, has no
// GLSL.std.450 import or has a layout the rewrite does not know; the caller then keeps the module as it is.
// *n_mul, *n_add: operations rewritten.
uint32_t *spirv_precise_fma(const uint32_t *w, uint64_t n, uint64_t *out_n, unsigned *n_mul, unsigned *n_add);

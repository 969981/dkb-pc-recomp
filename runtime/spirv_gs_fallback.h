// Geometry-stage fallback for devices without one (MoltenVK): the module rewrites behind vk_exec_draw.c gs_fallback.
#pragma once
#include <stdint.h>

// The host buffer both rewritten stages share, a storage buffer of 32-bit words at set 0, binding `binding`:
//   [GSFB_HDR_TRIS]   triangles in the draw (the compute stage's invocation count)
//   [GSFB_HDR_MINV]   lowest vertex index the draw fetches (index + base vertex)
//   [GSFB_HDR_INDEX]  first word of the index list: three absolute vertex indices per triangle
//   [GSFB_HDR_VERTEX] first word of the vertex records: one per vertex from MINV on, gsfb_stride(locs) words each
//   [GSFB_HDR_EMIT]   first word of the emit region: GSFB_EMIT_WORDS a triangle, the gl_Position of each vertex the
//                     geometry stage emitted for it (four slots of four words, the fourth taking any emit past the
//                     third), zero where it emitted none
// A record holds gl_Position, then the vec4 of each Location set in locs in ascending order, as raw float bits.
enum { GSFB_HDR_TRIS, GSFB_HDR_MINV, GSFB_HDR_INDEX, GSFB_HDR_VERTEX, GSFB_HDR_EMIT, GSFB_HDR_WORDS = 5,
       GSFB_LOCAL_SIZE = 64, GSFB_EMIT_WORDS = 16 };
static inline uint32_t gsfb_stride(uint32_t locs) { return 4u * (1u + (uint32_t)__builtin_popcount(locs)); }

// The vertex stage w with stores added before each return of its entry point: its gl_Position and the vec4 outputs at
// the Locations in locs go to the record of gl_VertexIndex. NULL when the module is not a vertex stage of the shape
// the rewrite knows (an output in locs that is not a vec4 of floats, no Position output). The caller frees the result.
uint32_t *spirv_gs_capture_vs(const uint32_t *w, uint64_t n, uint32_t binding, uint32_t locs, uint64_t *out_n);

// The triangle geometry stage w as a compute stage of GSFB_LOCAL_SIZE invocations a group, one invocation a triangle:
// its per-vertex inputs (gl_in[].gl_Position and the vec4 arrays at the Locations in locs) are read from the host
// buffer and its outputs become private variables. When it emits a triangle strip of at most three vertices, each
// EmitVertex stores gl_Position to the triangle's emit slots and *emits is 1 (the depth pass draws them); otherwise the
// emits go away and *emits is 0. EndPrimitive goes away. NULL when the stage reads an input the rewrite does not supply (another gl_PerVertex member, a Location
// outside locs, gl_PrimitiveIDIn, gl_InvocationID) or is not of the shape it knows.
uint32_t *spirv_gs_compute(const uint32_t *w, uint64_t n, uint32_t binding, uint32_t locs, uint64_t *out_n, int *emits);

// A vertex stage that reads only the host buffer at binding `binding`: vertex v sets gl_Position to emit slot v % 3 of
// triangle v / 3. Drawn as a triangle list of three vertices a triangle, it rasterises what the geometry stage emitted.
uint32_t *spirv_gs_depth_vs(uint32_t binding, uint64_t *out_n);

// The Locations the geometry stage w reads per-vertex inputs from, as a mask; ~0u when w is not a geometry stage or
// reads one past Location 31.
uint32_t spirv_gs_input_locs(const uint32_t *w, uint64_t n);

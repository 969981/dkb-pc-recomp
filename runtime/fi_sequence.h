// The number a frame's inputs carry for the frame generators (VkFiInputs.sequence, set in vk_fsr3fi.c): two frames
// are neighbours for a generator, so that it may make a frame between them and keep its history, only when the
// second one's number is the first one's plus 1. That must fail whenever something came between the two:
//   - a frame whose inputs were noted and never presented (noted again before a present took them), and
//   - a frame that was presented without inputs (no scene, or an upscaler that gave none): the generators were not
//     handed it, so the picture they hold is no longer the one shown before the next frame.
// So every note of inputs takes the next number, and so does every present that finds none to take. No Vulkan here:
// tests/fi_sequence_test.c runs it against a model that looks at the frames themselves.
#ifndef FI_SEQUENCE_H
#define FI_SEQUENCE_H

#include <stdint.h>

typedef struct { uint64_t count; } FiSequence;

// A frame's inputs are noted: its number.
static inline uint64_t fi_sequence_noted(FiSequence *s) { return ++s->count; }
// A present takes what was noted for it. had_inputs: there was something to take.
static inline void fi_sequence_taken(FiSequence *s, int had_inputs) {
    if (!had_inputs) s->count++;
}

#endif

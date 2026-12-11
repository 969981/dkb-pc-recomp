// The numbering of the frame generators' inputs (runtime/fi_sequence.h) against a model that keeps the frames
// themselves. Built and run by tests/fi_sequence_test.py.
#include <stdio.h>
#include <stdlib.h>

#include "fi_sequence.h"

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// What vk_fsr3fi.c does with it: one slot of noted inputs, taken once by a present.
typedef struct { FiSequence seq; int valid; uint64_t number; int frame; } Slot;
static void note(Slot *s, int frame, int has_inputs) {   // vk_fsr3fi_note: a frame without inputs clears the slot
    s->valid = 0;
    if (has_inputs) s->valid = 1, s->number = fi_sequence_noted(&s->seq), s->frame = frame;
}
static int take(Slot *s, uint64_t *number, int *frame) {   // vk_fsr3fi_take
    const int had = s->valid;
    fi_sequence_taken(&s->seq, had);
    if (had) *number = s->number, *frame = s->frame;
    s->valid = 0;
    return had;
}

int main(void) {
    // ---- the cases, one each
    {   // two frames with inputs, each presented: neighbours
        Slot s = {0}; uint64_t a = 0, b = 0; int f;
        note(&s, 1, 1), take(&s, &a, &f), note(&s, 2, 1), take(&s, &b, &f);
        CHECK(b == a + 1);
    }
    {   // a present without a note between them (a frame the upscaler did not run for)
        Slot s = {0}; uint64_t a = 0, b = 0; int f;
        note(&s, 1, 1), take(&s, &a, &f);
        CHECK(!take(&s, &b, &f));
        note(&s, 3, 1), take(&s, &b, &f);
        CHECK(b != a + 1);
    }
    {   // a present of a frame noted as having no inputs
        Slot s = {0}; uint64_t a = 0, b = 0; int f;
        note(&s, 1, 1), take(&s, &a, &f), note(&s, 2, 0);
        CHECK(!take(&s, &b, &f));
        note(&s, 3, 1), take(&s, &b, &f);
        CHECK(b != a + 1);
    }
    {   // a frame noted and never presented
        Slot s = {0}; uint64_t a = 0, b = 0; int f;
        note(&s, 1, 1), take(&s, &a, &f), note(&s, 2, 1), note(&s, 3, 1), take(&s, &b, &f);
        CHECK(b != a + 1 && f == 3);
    }
    {   // several presents without inputs, then two frames with: those two are neighbours again
        Slot s = {0}; uint64_t a = 0, b = 0; int f;
        for (int i = 0; i < 5; i++) CHECK(!take(&s, &a, &f));
        note(&s, 6, 1), take(&s, &a, &f), note(&s, 7, 1), take(&s, &b, &f);
        CHECK(b == a + 1);
    }

    // ---- random runs against the model. A game frame is: maybe a note (with or without inputs), maybe a present.
    // The model: the present before this one and this one are neighbours when both took inputs, of two frames noted
    // one right after the other, with no present between them.
    srand(11);
    for (int run = 0; run < 2000; run++) {
        Slot s = {0};
        int have_last = 0, last_frame = 0, last_present = 0, presents = 0;
        int last_noted_with_inputs = 0, noted_before_that = 0;   // the frames of the last two notes with inputs
        uint64_t last_number = 0;
        for (int frame = 1; frame <= 60; frame++) {
            if (rand() % 8) {
                const int has = rand() % 5 != 0;
                note(&s, frame, has);
                if (has) noted_before_that = last_noted_with_inputs, last_noted_with_inputs = frame;
            }
            if (rand() % 7 == 0) continue;   // not presented
            uint64_t number = 0;
            int of = 0;
            const int had = take(&s, &number, &of);
            presents++;
            if (had) {
                const int neighbours = last_present == presents - 1 && of == last_noted_with_inputs &&
                                       last_frame == noted_before_that;
                // the first inputs a generator is handed have nothing before them: it knows that itself
                if (have_last) CHECK((number == last_number + 1) == neighbours);
                have_last = 1, last_number = number, last_frame = of, last_present = presents;
            }
        }
    }
    printf("fi sequence: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}

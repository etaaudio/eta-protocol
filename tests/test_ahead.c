/* The list of missing places against a plain mark for each frame, with packets lost, swapped and doubled. SPDX-License-Identifier: MIT */
#define ETA_AHEAD_HOLES 12   /* small, so that it fills up */
#include "eta_ahead.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

enum { N = 4000 };
static uint8_t have[N];
static eta_ahead a;

static void same(void)
{
    uint64_t p = a.base, to = a.hi;
    while (p < a.hi && have[p]) p++;
    assert(p == eta_ahead_arrived_to(&a));
    for (int i = 0; i < a.n; i++) {
        assert(a.hole[i].from < a.hole[i].to && a.hole[i].to < a.hi && a.hole[i].from >= a.base && (!i || a.hole[i - 1].to < a.hole[i].from));
        for (uint64_t k = a.hole[i].from; k < a.hole[i].to; k++) { assert(!have[k]); have[k] = 2; }
    }
    for (p = a.base; p < to; p++) assert(have[p]);   /* what is neither here nor in the list */
    for (; p < N; p++) assert(!have[p]);
    for (p = a.base; p < to; p++) if (have[p] == 2) have[p] = 0;
}

int main(void)
{
    int full = 0, none = 0, split = 0;
    srand(1);
    for (int round = 0; round < 400; round++) {
        memset(have, 0, sizeof have);
        eta_ahead_reset(&a);
        for (int step = 0; step < 600; step++) {
            uint64_t from = a.hi + (rand() % 5 ? 0 : (uint64_t)(rand() % 60)), to;
            if (rand() % 3 == 0 && a.hi) from = (uint64_t)rand() % a.hi;                       /* late, or once more */
            if (rand() % 3 == 0 && a.n) from = a.hole[rand() % a.n].from + (uint64_t)(rand() % 9);   /* asked for again */
            to = from + (uint64_t)(rand() % 30);
            if (to > N) break;
            int any = 0, before = a.n, rc;
            for (uint64_t p = from; p < to; p++) any |= p >= a.base && !have[p];
            rc = eta_ahead_add(&a, from, to);
            if (rc < 0) { assert(before == ETA_AHEAD_HOLES); full++; }
            else {
                assert(rc == any);
                for (uint64_t p = from; p < to; p++) if (p >= a.base) have[p] = 1;
                none += !rc;
                split += rc && a.n > before && to < a.hi;
            }
            same();
            if (rand() % 20 == 0) { eta_ahead_pass(&a, a.base + (uint64_t)(rand() % 80)); if (a.base >= N) break; same(); }
        }
    }
    assert(full && none && split);

    uint8_t b[ETA_CTRL_MAX], got[ETA_NACK_MAX * 12];
    eta_ahead_reset(&a);
    for (int i = 1; i <= ETA_AHEAD_HOLES; i++) assert(eta_ahead_add(&a, (uint64_t)i * 1000, (uint64_t)i * 1000 + 10) == 1);
    assert(eta_ahead_add(&a, 99999, 100000) == -1);
    eta_ctrl_begin(b, sizeof b, ETA_T_NACK, 7);
    assert(!eta_ahead_nack(&a, b, sizeof b));
    int len = eta_ctrl_finish(b);
    assert(eta_validate(b, (size_t)len, 0) == len && eta_tlv_join(b, (size_t)len, ETA_TAG_MISSING, got, sizeof got) == 12 * ETA_AHEAD_HOLES);
    assert(eta_get64(got) == 0 && eta_get32(got + 8) == 1000 && eta_get64(got + 12) == 1010 && eta_get32(got + 20) == 990);
    printf("ok ahead: %d times full, %d with nothing new, %d in the middle of a hole\n", full, none, split);
    return 0;
}

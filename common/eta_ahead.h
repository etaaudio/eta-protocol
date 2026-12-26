/* Songs sent ahead (SPEC 10.4, revision 1.19), the receiver's side: which places have arrived, and which are missing.
 * Packets come almost in order, so it is a short list of holes, not a mark for each frame. Pure: no clocks, no I/O,
 * real-time safe. In a header, so that no program has to list another file. SPDX-License-Identifier: MIT */
#ifndef ETA_AHEAD_H
#define ETA_AHEAD_H

#include "eta_proto.h"
#include <string.h>

#ifndef ETA_AHEAD_HOLES
#define ETA_AHEAD_HOLES 1024
#endif
#define ETA_NACK_MAX 100   /* missing ranges in one NACK */

typedef struct { uint64_t from, to; } eta_range;
typedef struct {
    uint64_t base, hi;   /* the next frame to play, and just past the newest that arrived */
    int n;               /* holes between them, by place, never touching each other */
    eta_range hole[ETA_AHEAD_HOLES];
} eta_ahead;

static inline void eta_ahead_reset(eta_ahead *a) { a->base = a->hi = 0; a->n = 0; }
static inline uint64_t eta_ahead_arrived_to(const eta_ahead *a) { return a->n ? a->hole[0].from : a->hi; }

/* Frames from..to arrived. 1: store them; 0: nothing new in them; -1: the list is full, drop them, they are asked for again. */
static inline int eta_ahead_add(eta_ahead *a, uint64_t from, uint64_t to)
{
    if (from < a->base) from = a->base;
    if (from >= to) return 0;
    int i = 0, fresh = to > a->hi;
    if (from > a->hi) {
        if (a->n == ETA_AHEAD_HOLES) return -1;
        a->hole[a->n++] = (eta_range){ a->hi, from };
        a->hi = to;
        return 1;
    }
    while (i < a->n && a->hole[i].to <= from) i++;
    if (i < a->n && a->hole[i].from < from && a->hole[i].to > to) {   /* in the middle of one: two are left */
        if (a->n == ETA_AHEAD_HOLES) return -1;
        memmove(&a->hole[i + 1], &a->hole[i], (size_t)(a->n - i) * sizeof *a->hole);
        a->n++;
        a->hole[i].to = from;
        a->hole[i + 1].from = to;
        return 1;
    }
    if (i < a->n && a->hole[i].from < from) { a->hole[i++].to = from; fresh = 1; }
    int k = i;
    while (k < a->n && a->hole[k].to <= to) k++;
    if (k > i) {
        memmove(&a->hole[i], &a->hole[k], (size_t)(a->n - k) * sizeof *a->hole);
        a->n -= k - i;
        fresh = 1;
    }
    if (i < a->n && a->hole[i].from < to) { a->hole[i].from = to; fresh = 1; }
    if (to > a->hi) a->hi = to;
    return fresh;
}

/* Played, or given up, up to here. */
static inline void eta_ahead_pass(eta_ahead *a, uint64_t to)
{
    int k = 0;
    if (to <= a->base) return;
    a->base = to;
    if (to > a->hi) a->hi = to;
    while (k < a->n && a->hole[k].to <= to) k++;
    if (k) memmove(a->hole, a->hole + k, (size_t)(a->n -= k) * sizeof *a->hole);
    if (a->n && a->hole[0].from < to) a->hole[0].from = to;
}

/* Adds the first holes to a NACK; 0, or what eta_ctrl_add_tlv says. Read them with eta_tlv_join, 12 bytes each. */
static inline int eta_ahead_nack(const eta_ahead *a, uint8_t *b, size_t cap)
{
    uint8_t v[21 * 12];
    int most = a->n < ETA_NACK_MAX ? a->n : ETA_NACK_MAX, rc = 0;
    for (int i = 0; i < most && rc >= 0;) {
        int k = 0;
        for (; k < 21 && i < most; k++, i++) {
            uint64_t len = a->hole[i].to - a->hole[i].from;
            eta_put64(v + 12 * k, a->hole[i].from);
            eta_put32(v + 12 * k + 8, len > UINT32_MAX ? UINT32_MAX : (uint32_t)len);
        }
        rc = eta_ctrl_add_tlv(b, cap, ETA_TAG_MISSING, v, (uint8_t)(12 * k));
    }
    return rc < 0 ? rc : 0;
}
#endif

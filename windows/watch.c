/* SPDX-License-Identifier: MIT */
#include "watch.h"
#include <stddef.h>

static struct watch_slot *slot_of(struct watch *w, struct watch_id id) {
    for (unsigned k = 0; k < WATCH_MAX; ++k)
        if (w->s[k].state != WATCH_FREE && w->s[k].id.disk == id.disk && w->s[k].id.partition == id.partition) return &w->s[k];
    return NULL;
}

int watch_whole(const uint64_t *starts, unsigned n) {
    for (unsigned k = 0; k < n; ++k) if (starts[k]) return 0;
    return 1;
}

/* The first letter from D that neither Windows nor a drive of ours (which may not be up yet) has. */
static int free_letter(const struct watch *w, uint32_t letters) {
    for (unsigned k = 0; k < WATCH_MAX; ++k)
        if (w->s[k].state == WATCH_OPEN) letters |= 1u << (w->s[k].letter - 'A');
    for (int c = 'D'; c <= 'Z'; ++c)
        if (!(letters >> (c - 'A') & 1)) return c;
    return 0;
}

static void start(struct watch *w, struct watch_slot *s, uint32_t letters, const struct watch_ops *o) {
    s->letter = free_letter(w, letters);
    s->asked = 0;
    s->program = s->stop = NULL;
    ++s->tries;
    s->state = s->letter && !o->start(o->ctx, s) ? WATCH_OPEN : WATCH_ENDED;
}

void watch_seen(struct watch *w, const struct watch_id *there, unsigned n, uint32_t letters, const struct watch_ops *o) {
    /* Those pulled out are forgotten; one that's still served ends by itself, and is forgotten then. */
    for (unsigned k = 0; k < WATCH_MAX; ++k) {
        struct watch_slot *s = &w->s[k];
        unsigned i = 0;
        if (s->state == WATCH_FREE || s->state == WATCH_OPEN) continue;
        while (i < n && (there[i].disk != s->id.disk || there[i].partition != s->id.partition)) ++i;
        if (i == n) s->state = WATCH_FREE;
    }
    for (unsigned i = 0; i < n; ++i) {
        struct watch_slot *s = slot_of(w, there[i]);
        if (!s) {
            for (unsigned k = 0; k < WATCH_MAX && !s; ++k)
                if (w->s[k].state == WATCH_FREE) s = &w->s[k];
            if (!s) continue;               /* (more than we hold: it's opened when another goes) */
            s->id = there[i];
            s->tries = 0;
            start(w, s, letters, o);
        } else if (s->state == WATCH_ENDED) {
            if (s->tries < WATCH_TRIES) start(w, s, letters, o); else s->state = WATCH_SHUT;
        }
    }
}

void watch_ended(struct watch *w, struct watch_slot *s, const struct watch_ops *o) {
    (void)w;
    if (s->state != WATCH_OPEN) return;
    o->drop(o->ctx, s);
    s->program = s->stop = NULL;
    s->state = s->asked ? WATCH_SHUT : WATCH_ENDED;
}

int watch_close(struct watch *w, int letter, const struct watch_ops *o) {
    for (unsigned k = 0; k < WATCH_MAX; ++k) {
        struct watch_slot *s = &w->s[k];
        if (s->state != WATCH_OPEN || s->letter != letter) continue;
        if (!s->asked) { s->asked = 1; o->ask(o->ctx, s); }
        return 1;
    }
    return 0;
}

void watch_afresh(struct watch *w) {
    for (unsigned k = 0; k < WATCH_MAX; ++k)
        if (w->s[k].state == WATCH_SHUT || w->s[k].state == WATCH_ENDED) w->s[k].state = WATCH_FREE;
}

unsigned watch_close_all(struct watch *w, const struct watch_ops *o) {
    unsigned n = 0;
    for (unsigned k = 0; k < WATCH_MAX; ++k)
        if (w->s[k].state == WATCH_OPEN) n += (unsigned)watch_close(w, w->s[k].letter, o);
    return n;
}

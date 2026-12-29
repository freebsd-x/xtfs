/* SPDX-License-Identifier: MIT
 * watch.c by itself: sticks plugged in, closed, pulled out, failing, and all of it at random. */
#include "watch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int done, bad;
#define CHECK(x) do { ++done; if (!(x)) { ++bad; printf("WRONG at line %d: %s\n", __LINE__, #x); } } while (0)

static int running, started, asked, fails;   /* programs alive; counts; fails: the next starts that fail */
static char token[64];

static int t_start(void *c, struct watch_slot *s) {
    (void)c;
    if (fails) { --fails; return -1; }
    ++running; ++started;
    s->program = &token[started % 64];
    s->stop = token;
    return 0;
}
static void t_ask(void *c, struct watch_slot *s) { (void)c; CHECK(s->stop == token); ++asked; }
static void t_drop(void *c, struct watch_slot *s) { (void)c; CHECK(s->program != NULL); --running; }
static const struct watch_ops ops = {NULL, t_start, t_ask, t_drop};

static struct watch_slot *open_at(struct watch *w, int letter) {
    for (unsigned k = 0; k < WATCH_MAX; ++k)
        if (w->s[k].state == WATCH_OPEN && w->s[k].letter == letter) return &w->s[k];
    return NULL;
}
static unsigned count(const struct watch *w, enum watch_state st) {
    unsigned n = 0;
    for (unsigned k = 0; k < WATCH_MAX; ++k) n += w->s[k].state == st;
    return n;
}

static void by_hand(void) {
    struct watch w;
    const struct watch_id one[] = {{1, 0}}, two[] = {{1, 0}, {2, 1}};
    const uint32_t cd = 1u << 2 | 1u << 3;  /* C and D are Windows's */
    memset(&w, 0, sizeof w);
    watch_seen(&w, NULL, 0, cd, &ops);
    CHECK(!running);
    watch_seen(&w, one, 1, cd, &ops);       /* plugged in: E */
    CHECK(running == 1 && open_at(&w, 'E'));
    watch_seen(&w, one, 1, cd | 1u << 4, &ops);         /* seen again, its letter now taken (by itself) */
    CHECK(running == 1 && started == 1);
    watch_seen(&w, two, 2, cd | 1u << 4, &ops);         /* a second one: F */
    CHECK(running == 2 && open_at(&w, 'F') && open_at(&w, 'F')->id.disk == 2);
    CHECK(!watch_close(&w, 'G', &ops) && asked == 0);
    CHECK(watch_close(&w, 'E', &ops) && asked == 1);    /* closed by the person */
    CHECK(watch_close(&w, 'E', &ops) && asked == 1);    /* (asked twice: told once) */
    watch_ended(&w, open_at(&w, 'E'), &ops);
    CHECK(running == 1 && count(&w, WATCH_SHUT) == 1);
    watch_seen(&w, two, 2, cd | 1u << 5, &ops);         /* still in: not opened again */
    CHECK(running == 1 && started == 2);
    watch_afresh(&w);                       /* formatted meanwhile, and the service told: opened again */
    watch_seen(&w, two, 2, cd | 1u << 5, &ops);
    CHECK(running == 2 && started == 3 && open_at(&w, 'E'));
    CHECK(watch_close(&w, 'E', &ops) && asked == 2);
    watch_ended(&w, open_at(&w, 'E'), &ops);
    watch_seen(&w, two + 1, 1, cd | 1u << 5, &ops);     /* pulled out */
    CHECK(count(&w, WATCH_SHUT) == 0);
    watch_seen(&w, two, 2, cd | 1u << 5, &ops);         /* and in again: opened, at E */
    CHECK(running == 2 && started == 4 && open_at(&w, 'E'));
    /* Pulled out while open: its program ends by itself, then it's forgotten. */
    watch_seen(&w, one, 1, cd | 1u << 4, &ops);
    CHECK(running == 2);
    watch_ended(&w, open_at(&w, 'F'), &ops);
    watch_seen(&w, one, 1, cd | 1u << 4, &ops);
    CHECK(running == 1 && count(&w, WATCH_FREE) == WATCH_MAX - 1);
    /* One that can't be opened is tried three times, then left until it's pulled out. */
    watch_ended(&w, open_at(&w, 'E'), &ops);
    CHECK(count(&w, WATCH_ENDED) == 1);
    for (int i = 0; i < 5; ++i) {
        watch_seen(&w, one, 1, cd, &ops);
        if (open_at(&w, 'E')) watch_ended(&w, open_at(&w, 'E'), &ops);
    }
    CHECK(started == 6 && !running && count(&w, WATCH_SHUT) == 1);
    watch_seen(&w, NULL, 0, cd, &ops);
    CHECK(count(&w, WATCH_FREE) == WATCH_MAX);
    /* A start that fails counts as a try; no letter left: not started at all. */
    fails = 2;
    watch_seen(&w, one, 1, cd, &ops);
    watch_seen(&w, one, 1, cd, &ops);
    CHECK(!running && count(&w, WATCH_ENDED) == 1);
    watch_seen(&w, one, 1, cd, &ops);
    CHECK(running == 1 && started == 7);
    CHECK(watch_close_all(&w, &ops) == 1 && asked == 3);
    watch_ended(&w, open_at(&w, 'E'), &ops);
    watch_seen(&w, NULL, 0, cd, &ops);
    watch_seen(&w, one, 1, 0xFFFFFFFFu, &ops);
    CHECK(!running && started == 7 && count(&w, WATCH_ENDED) == 1);
    watch_seen(&w, NULL, 0, cd, &ops);
    CHECK(count(&w, WATCH_FREE) == WATCH_MAX && !running);
}

static void whole(void) {
    const uint64_t made_up[] = {0}, one[] = {1 << 20}, both[] = {0, 4 << 20};
    CHECK(watch_whole(NULL, 0));
    CHECK(watch_whole(made_up, 1));
    CHECK(!watch_whole(one, 1));
    CHECK(!watch_whole(both, 2));
}

static void at_random(unsigned seed) {
    struct watch w;
    int in[40] = {0};                       /* which of 40 volumes are plugged in */
    memset(&w, 0, sizeof w);
    srandom(seed);
    running = fails = 0;
    for (int step = 0; step < 20000; ++step) {
        const long r = random() % 100;
        if (r < 30) in[random() % 40] ^= 1;
        else if (r < 40) watch_close(&w, 'A' + (int)(random() % 26), &ops);
        else if (r < 60) {                  /* a program ends: asked, pulled out, or by a fault */
            struct watch_slot *s = &w.s[random() % WATCH_MAX];
            if (s->state == WATCH_OPEN) watch_ended(&w, s, &ops);
        } else if (r < 63) fails = (int)(random() % 3);
        else if (r < 65) watch_afresh(&w);
        else {
            struct watch_id there[40];
            unsigned n = 0, open = 0, seen = 0;
            const uint32_t taken = (uint32_t)random() & 0x00FFFFFFu;
            for (unsigned k = 0; k < 40; ++k) if (in[k]) there[n++] = (struct watch_id){k / 4, k % 4};
            watch_seen(&w, there, n, taken | 7u, &ops);
            for (unsigned k = 0; k < WATCH_MAX; ++k) {
                const struct watch_slot *s = &w.s[k];
                if (s->state == WATCH_FREE) continue;
                open += s->state == WATCH_OPEN;
                CHECK(s->tries >= 1 && s->tries <= WATCH_TRIES);
                if (s->state == WATCH_OPEN) {
                    CHECK(s->letter >= 'D' && s->letter <= 'Z' && s->program);
                    for (unsigned j = 0; j < k; ++j)        /* no letter and no volume twice */
                        CHECK(w.s[j].state != WATCH_OPEN || w.s[j].letter != s->letter);
                } else CHECK(in[s->id.disk * 4 + s->id.partition]);         /* (those not in are forgotten) */
                for (unsigned j = 0; j < k; ++j)
                    CHECK(w.s[j].state == WATCH_FREE || w.s[j].id.disk != s->id.disk || w.s[j].id.partition != s->id.partition);
                ++seen;
            }
            CHECK((int)open == running);
            (void)seen;
        }
    }
}

int main(void) {
    by_hand();
    whole();
    for (unsigned seed = 1; seed <= 20; ++seed) at_random(seed);
    printf("%s: %d checks, %d wrong\n", bad ? "WRONG" : "watch ok", done, bad);
    return bad != 0;
}

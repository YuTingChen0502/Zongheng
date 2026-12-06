/* worldio.c - World <-> bytes; see worldio.h */
#include "worldio.h"

#include <string.h>

typedef struct {
    uint8_t *p;
    const uint8_t *q;
    size_t len, cap;
    int err;
} Io;

/* One routine walks the fields for both directions, so pack and unpack can never disagree. */
static void io_n(Io *io, void *v, int bytes)
{
    if (io->err || io->len + (size_t)bytes > io->cap) {
        io->err = 1;
        return;
    }
    uint64_t x = 0;
    if (io->p) {
        if (bytes == 1)
            x = *(uint8_t *)v;
        else if (bytes == 2)
            x = *(uint16_t *)v;
        else if (bytes == 4)
            x = *(uint32_t *)v;
        else
            x = *(uint64_t *)v;
        for (int i = bytes - 1; i >= 0; i--)
            io->p[io->len++] = (uint8_t)(x >> (8 * i));
    } else {
        for (int i = 0; i < bytes; i++)
            x = x << 8 | io->q[io->len++];
        if (bytes == 1)
            *(uint8_t *)v = (uint8_t)x;
        else if (bytes == 2)
            *(uint16_t *)v = (uint16_t)x;
        else if (bytes == 4)
            *(uint32_t *)v = (uint32_t)x;
        else
            *(uint64_t *)v = x;
    }
}

static void io_bool(Io *io, bool *b)
{
    uint8_t v = *b;
    io_n(io, &v, 1);
    if (!io->p)
        *b = v != 0;
}

#define F(x) io_n(io, &(x), (int)sizeof(x))

static void walk(Io *io, World *w)
{
    F(w->tick);
    for (int r = 0; r < MAX_R; r++) {
        Region *g = &w->region[r];
        F(g->owner);
        for (int k = 0; k < MAX_P; k++)
            F(g->units[k]);
        F(g->object);
        F(g->timer_side);
        F(g->timer_ticks);
        F(g->standoff_since);
    }
    for (int i = 0; i < MAX_P; i++) {
        Alliance *a = &w->alliance[i];
        io_bool(io, &a->used);
        F(a->region);
        F(a->leader);
        for (int k = 0; k < MAX_P; k++)
            F(a->members[k]);
        F(a->nmembers);
        F(a->march);
    }
    for (int i = 0; i < MAX_MARCH; i++) {
        March *m = &w->march[i];
        io_bool(io, &m->used);
        F(m->depart_id);
        F(m->player);
        F(m->from);
        F(m->count);
        F(m->arrive_tick);
        F(m->dest);
        for (int b = 0; b < COMMIT_LEN; b++)
            F(m->commit[b]);
        io_bool(io, &m->defected);
        F(m->follow);
    }
    for (int k = 0; k < MAX_P; k++) {
        F(w->score[k]);
        F(w->hand_count[k]);
        io_bool(io, &w->offline[k]);
        F(w->allow[k]);
        F(w->line[k]);
        F(w->intent[k].leader);
        F(w->intent[k].region);
    }
    F(w->next_object_tick);
    F(w->rng.s);
}

int world_pack(const World *w, uint8_t *out, size_t cap)
{
    Io io = {out, NULL, 0, cap, 0};
    World tmp = *w; /* walk() takes a non-const World for the unpack direction */
    walk(&io, &tmp);
    return io.err ? -1 : (int)io.len;
}

int world_unpack(const uint8_t *in, size_t len, World *w)
{
    Io io = {NULL, in, 0, len, 0};
    World tmp;
    memset(&tmp, 0, sizeof tmp);
    walk(&io, &tmp);
    if (io.err || io.len != len)
        return -1;
    for (int i = 0; i < MAX_P; i++)
        if (tmp.alliance[i].nmembers > MAX_P)
            return -1;
    *w = tmp;
    return 0;
}

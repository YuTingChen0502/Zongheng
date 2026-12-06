/* log_writer.c - command log writer thread (design doc 5.11, 5.12) */
#include "server.h"

/* ---------- log thread ---------- */

typedef struct LogRec {
    struct LogRec *next;
    uint32_t tick;
    uint8_t player;
    uint16_t len;
    uint8_t data[];
} LogRec;

static struct {
    pthread_mutex_t mx;
    pthread_cond_t cv;
    LogRec *head, *tail;
    bool closing;
    FILE *f;
    pthread_t th;
} logq = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL, false, NULL, 0};

static void put_u8(FILE *f, uint8_t v) { fputc(v, f); }
static void put_u16(FILE *f, uint16_t v) { put_u8(f, (uint8_t)(v >> 8)); put_u8(f, (uint8_t)v); }
static void put_u32(FILE *f, uint32_t v) { put_u16(f, (uint16_t)(v >> 16)); put_u16(f, (uint16_t)v); }
static void put_u64(FILE *f, uint64_t v) { put_u32(f, (uint32_t)(v >> 32)); put_u32(f, (uint32_t)v); }

static void *log_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&logq.mx);
    for (;;) {
        while (!logq.head && !logq.closing)
            pthread_cond_wait(&logq.cv, &logq.mx);
        LogRec *batch = logq.head;
        logq.head = logq.tail = NULL;
        bool closing = logq.closing;
        pthread_mutex_unlock(&logq.mx);

        while (batch) { /* write outside the lock */
            LogRec *r = batch;
            batch = r->next;
            put_u32(logq.f, r->tick);
            put_u8(logq.f, r->player);
            put_u16(logq.f, r->len);
            fwrite(r->data, 1, r->len, logq.f);
            free(r);
        }
        fflush(logq.f);
        if (closing)
            return NULL;
        pthread_mutex_lock(&logq.mx);
    }
}

/* Log file: "ZHLOG1" | version u8 | players u8 | preset u8 | match_ticks u32 | seed u64 |
 *           map_len u16 | map text | then records: tick u32 | player u8 | len u16 | tick-command payload.
 * A record with player = 0x80 | p and len 0 marks player p offline from that tick (5.7, R7.4);
 * player = 0x40 | p and len 0 marks it back from that tick (rejoin, version 3).
 * Commands relayed during a drop are logged when the drop finishes, so records are not
 * strictly in tick order; a replay should index them by (tick, player). */
int log_open(const char *path, const SetupMsg *s)
{
    logq.f = fopen(path, "wb");
    if (!logq.f)
        return -1;
    fwrite("ZHLOG1", 1, 6, logq.f);
    put_u8(logq.f, 3); /* 2: offline markers, 3: online markers */
    put_u8(logq.f, s->nplayers);
    put_u8(logq.f, s->preset);
    put_u32(logq.f, s->match_ticks);
    put_u64(logq.f, s->seed);
    put_u16(logq.f, s->map_len);
    fwrite(s->map_text, 1, s->map_len, logq.f);
    return pthread_create(&logq.th, NULL, log_main, NULL) == 0 ? 0 : -1;
}

void log_push(uint32_t tick, int player, const uint8_t *data, uint16_t len)
{
    LogRec *r = malloc(sizeof *r + len);
    if (!r)
        return;
    r->next = NULL;
    r->tick = tick;
    r->player = (uint8_t)player;
    r->len = len;
    if (len)
        memcpy(r->data, data, len);
    pthread_mutex_lock(&logq.mx);
    if (logq.tail)
        logq.tail->next = r;
    else
        logq.head = r;
    logq.tail = r;
    pthread_cond_signal(&logq.cv);
    pthread_mutex_unlock(&logq.mx);
}

void log_close(void)
{
    if (!logq.f)
        return;
    pthread_mutex_lock(&logq.mx);
    logq.closing = true;
    pthread_cond_signal(&logq.cv);
    pthread_mutex_unlock(&logq.mx);
    pthread_join(logq.th, NULL);
    fclose(logq.f);
    logq.f = NULL;
}

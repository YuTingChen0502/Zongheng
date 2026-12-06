/* timer.c - timer thread and the timers it drives (5.11) */
#include "server.h"

void check_timers(void)
{
    int64_t now = now_ms();
    for (int i = 0; i < MAX_CONN; i++) {
        Conn *c = &S.conn[i];
        if (c->fd >= 0 && now - c->last_heard > HEARTBEAT_TIMEOUT_MS && S.state != S_ENDED)
            conn_close(i, "heartbeat timeout");
    }
    if (S.state == S_MESHING) {
        bool gone = false; /* someone left while meshing: no point waiting out the deadline */
        for (int p = 0; p < S.nplayers && !S.reseating; p++)
            gone |= S.by_player[p] >= 0 && S.conn[S.by_player[p]].fd < 0;
        if (S.reseating && now > S.mesh_deadline) {
            printf("[server] the bots for the empty seats never joined; giving up\n");
            S.exit_code = 1;
            S.quit = true;
        } else if (gone || (!S.reseating && now > S.mesh_deadline)) {
            mesh_timeout(gone ? "a player left" : "deadline");
        }
    }
    if (S.state == S_RUNNING)
        maybe_end(); /* someone may have gone offline while the rest already reported */
    while (waitpid(-1, NULL, WNOHANG) > 0)
        ; /* reap finished bots */
}

/* ---------- timer thread (5.11) ---------- */

static struct {
    pthread_t th;
    int pipe[2];      /* [0] read by the connection thread, [1] written by the timer thread */
    atomic_bool stop;
    bool running;
} T = {.pipe = {-1, -1}};

static void *timer_main(void *arg)
{
    (void)arg;
    struct timespec ts = {0, TIMER_MS * 1000000L};
    while (!atomic_load(&T.stop)) {
        nanosleep(&ts, NULL);
        ssize_t w = write(T.pipe[1], "t", 1); /* non-blocking: a full pipe already means "run the timers" */
        (void)w;
    }
    return NULL;
}

int timer_start(void)
{
    if (pipe(T.pipe) < 0)
        return -1;
    for (int k = 0; k < 2; k++)
        fcntl(T.pipe[k], F_SETFL, fcntl(T.pipe[k], F_GETFL) | O_NONBLOCK);
    atomic_store(&T.stop, false);
    if (pthread_create(&T.th, NULL, timer_main, NULL) != 0)
        return -1;
    T.running = true;
    return 0;
}

void timer_stop(void)
{
    if (T.running) {
        atomic_store(&T.stop, true);
        pthread_join(T.th, NULL);
        T.running = false;
    }
    for (int k = 0; k < 2; k++)
        if (T.pipe[k] >= 0)
            close(T.pipe[k]);
}

int timer_fd(void) { return T.pipe[0]; }

/* The timer thread ticked: drain its bytes and run the timers once. */
void on_timer(void)
{
    char buf[64];
    while (read(T.pipe[0], buf, sizeof buf) > 0)
        ;
    check_timers();
}

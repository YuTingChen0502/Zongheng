/* extras.c - the P1 additions on the player's side: secret missions (R1.6) and the voice line
 * (R6.4, experimental).
 *
 * Missions: the server tells us ours at the start and everyone's at the end; ui_bridge checks
 * them against the final world for the results screen.
 *
 * Voice: while we are on a secret line, `v` starts or stops our microphone. An external
 * recorder (sox's `rec`) writes 8 kHz 8-bit mu-law to a pipe; the network thread reads it in
 * the same select() loop as the sockets and sends MSG_VOICE frames straight to the other end
 * of the line, which pipes them into a player (sox's `play`). Override the two commands with
 * ZH_VOICE_REC / ZH_VOICE_PLAY (run by /bin/sh). Voice is not copied to a tap: only text is
 * (R6.6); the design doc lists that limit.
 */
#include <sys/wait.h>
#include <fcntl.h>

#include "client.h"
#include "mission.h"

/* ---------- secret missions ---------- */

void on_mission(const uint8_t *p, uint16_t len)
{
    Mission m = {len == 2 ? p[0] : 0, len == 2 ? p[1] : 0};
    if (len != 2 || !mission_valid(&G.map, G.n, G.me, &m)) {
        anomaly("server", MSG_MISSION);
        return;
    }
    G.mission = m;
    char text[64], line[UI_LOG_LEN];
    mission_text(&G.map, &m, text, sizeof text);
    snprintf(line, sizeof line, "秘密任務：%s（完成加 %d 分，只有你知道）", text, G.params.mission_centi / CENTI);
    log_line(TONE_GOOD, line);
    if (!G.ui && !G.quiet)
        say("secret mission: kind %u arg %u", m.kind, m.arg);
}

void on_missions(const uint8_t *p, uint16_t len)
{
    if (len < 1 || p[0] != G.n || len != 1 + 2 * G.n) {
        anomaly("server", MSG_MISSIONS);
        return;
    }
    for (int k = 0; k < G.n; k++) {
        G.missions[k].kind = p[1 + 2 * k];
        G.missions[k].arg = p[2 + 2 * k];
    }
    G.missions_known = true;
    for (int k = 0; k < G.n; k++) {
        char text[64], line[UI_LOG_LEN];
        bool done = mission_done(&G.world, &G.map, G.n, k, &G.missions[k]);
        mission_text(&G.map, &G.missions[k], text, sizeof text);
        snprintf(line, sizeof line, "%c 的秘密任務：%s，%s", 'A' + k, text, done ? "完成" : "沒完成");
        log_line(done ? TONE_GOOD : TONE_PLAIN, line);
    }
    /* the itest compares this with the server's line */
    if (!G.ui)
        say("missions revealed at tick %d; mine %s", G.world.tick,
            mission_done(&G.world, &G.map, G.n, G.me, &G.missions[G.me]) ? "DONE" : "not done");
}

/* ---------- voice line ---------- */

static const char *rec_cmd(void)
{
    const char *c = getenv("ZH_VOICE_REC");
    return c && *c ? c : "rec -q -t raw -r 8000 -e u-law -b 8 -c 1 - 2>/dev/null";
}

static const char *play_cmd(void)
{
    const char *c = getenv("ZH_VOICE_PLAY");
    return c && *c ? c : "play -q -t raw -r 8000 -e u-law -b 8 -c 1 - 2>/dev/null";
}

/* Is the default recorder installed? (An override is trusted as is.) */
static bool have_sox(void)
{
    if (getenv("ZH_VOICE_REC") && getenv("ZH_VOICE_PLAY"))
        return true;
    const char *path = getenv("PATH");
    if (!path)
        return false;
    char dir[512];
    for (const char *s = path; *s;) {
        const char *e = strchr(s, ':');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n > 0 && n < sizeof dir - 8) {
            memcpy(dir, s, n);
            snprintf(dir + n, sizeof dir - n, "/rec");
            if (access(dir, X_OK) == 0)
                return true;
        }
        s += n + (e ? 1 : 0);
    }
    return false;
}

/* Run `cmd` with one end of a pipe as its stdout (reading = true: we read it) or stdin. */
static pid_t spawn_pipe(const char *cmd, bool reading, int *fd)
{
    int pfd[2];
    if (pipe(pfd) < 0)
        return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        setpgid(0, 0); /* its own group, so stopping it stops a shell pipeline too */
        dup2(reading ? pfd[1] : pfd[0], reading ? STDOUT_FILENO : STDIN_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0)
            dup2(nul, reading ? STDIN_FILENO : STDOUT_FILENO);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(reading ? pfd[1] : pfd[0]);
    *fd = reading ? pfd[0] : pfd[1];
    fcntl(*fd, F_SETFL, fcntl(*fd, F_GETFL) | O_NONBLOCK);
    fcntl(*fd, F_SETFD, FD_CLOEXEC);
    return pid;
}

static void stop_child(pid_t *pid, int *fd)
{
    if (*fd >= 0)
        close(*fd);
    *fd = -1;
    if (*pid > 0) {
        kill(-*pid, SIGTERM);
        waitpid(*pid, NULL, 0);
    }
    *pid = -1;
}

/* Caller holds G.mx. */
bool voice_toggle(void)
{
    if (G.voice_rec_pid > 0) {
        stop_child(&G.voice_rec_pid, &G.voice_rec_fd);
        log_line(TONE_LINE, "語音密線：麥克風關閉");
        return true;
    }
    if (G.state != C_RUNNING || G.world.line[G.me] < 0)
        return false;
    if (!have_sox()) {
        log_line(TONE_BAD, "語音密線需要 sox（rec/play）：brew install sox 或 apt install sox");
        return false;
    }
    G.voice_rec_pid = spawn_pipe(rec_cmd(), true, &G.voice_rec_fd);
    if (G.voice_rec_pid < 0) {
        log_line(TONE_BAD, "語音密線：開不了錄音程式");
        return false;
    }
    G.voice_to = G.world.line[G.me];
    log_line(TONE_LINE, "語音密線：麥克風開啟，再按 v 關閉");
    return true;
}

/* The net thread: our microphone has data. Caller holds G.mx. */
void voice_read(void)
{
    uint8_t buf[2 + VOICE_CHUNK];
    ssize_t n = read(G.voice_rec_fd, buf + 2, VOICE_CHUNK);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
        stop_child(&G.voice_rec_pid, &G.voice_rec_fd);
        log_line(TONE_LINE, "語音密線：錄音結束");
        return;
    }
    if (n <= 0)
        return;
    int to = G.world.line[G.me];
    if (to < 0 || to != G.voice_to || G.peer_fd[to] < 0)
        return; /* hung up (voice_tick stops the recorder) or no direct link: voice is never relayed */
    buf[0] = (uint8_t)(G.voice_seq >> 8);
    buf[1] = (uint8_t)G.voice_seq;
    G.voice_seq++;
    G.voice_sent += (int)n;
    send_dest(to, MSG_VOICE, buf, (uint16_t)(2 + n));
}

/* A MSG_VOICE frame from player `from`. Played only while we are on a line with them. Caller holds G.mx. */
void on_voice(int from, const uint8_t *p, uint16_t len)
{
    if (G.state != C_RUNNING || G.world.line[G.me] != from || len < 2)
        return;
    if (G.voice_play_pid <= 0) {
        G.voice_play_pid = spawn_pipe(play_cmd(), false, &G.voice_play_fd);
        if (G.voice_play_pid < 0)
            return;
        char line[UI_LOG_LEN];
        snprintf(line, sizeof line, "語音密線：%c 在說話", 'A' + from);
        log_line(TONE_LINE, line);
    }
    ssize_t w = write(G.voice_play_fd, p + 2, (size_t)(len - 2)); /* full pipe: drop it, voice is lossy */
    if (w > 0)
        G.voice_heard += (int)w;
    G.voice_last = now_ms();
}

/* Every pass of the net loop: stop what no longer belongs to a line. Caller holds G.mx. */
void voice_tick(void)
{
    bool on_line = G.state == C_RUNNING && G.world.line[G.me] >= 0;
    if (G.voice_rec_pid > 0 && (!on_line || G.world.line[G.me] != G.voice_to)) {
        stop_child(&G.voice_rec_pid, &G.voice_rec_fd);
        log_line(TONE_LINE, "語音密線：密線已斷，麥克風關閉");
    }
    if (G.voice_play_pid > 0 && (!on_line || now_ms() - G.voice_last > VOICE_IDLE_MS))
        stop_child(&G.voice_play_pid, &G.voice_play_fd);
    if (G.test_voice && on_line && G.voice_rec_pid <= 0 && !G.voice_tried) {
        G.voice_tried = true; /* test hook: talk on the first line we get */
        voice_toggle();
    }
}

void voice_stop_all(void)
{
    stop_child(&G.voice_rec_pid, &G.voice_rec_fd);
    stop_child(&G.voice_play_pid, &G.voice_play_fd);
}

/* gui_host.c - 建立房間: run zh-server from the window, so hosting needs no second terminal
 *
 * The server is the same program as always (build/zh-server next to zh-gui), started with the
 * room's settings; its stdin is a pipe from us, so the lobby's 人數/地圖 type `seats N` / `map ID`,
 * the host's 開始 button just types `start`
 * (fill the empty seats with bots) and leaving types `quit`. Its output goes to
 * zh-server.log next to the programs. The match and its log (game.zhlog) are exactly what the
 * terminal way gives.
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "gui.h"

static pid_t pid = -1;
static int to_server = -1;
static int port;
static bool started;
static bool hosted; /* this window hosted the last room (stays true after zh-server exits at match end) */

static void say_server(const char *line)
{
    if (to_server >= 0 && write(to_server, line, strlen(line)) < 0) {
        close(to_server);
        to_server = -1;
    }
}

bool host_launch(int seats, bool standard, int map, bool intro, int listen_port, char *err, size_t errlen)
{
    if (host_alive())
        return true;
    const char *dir = GetApplicationDirectory(); /* ends with '/' */
    char server[600], client[600], root[600], logf[600];
    snprintf(server, sizeof server, "%szh-server", dir);
    snprintf(client, sizeof client, "%szh-client", dir);
    snprintf(logf, sizeof logf, "%szh-server.log", dir);
    snprintf(root, sizeof root, "%s..", dir); /* the repository: maps/ is there */
    if (access(server, X_OK) != 0) {
        snprintf(err, errlen, "找不到 %s（先執行 make）", server);
        return false;
    }
    char root_maps[640];
    snprintf(root_maps, sizeof root_maps, "%s/maps", root);
    bool have_root = access(root_maps, R_OK) == 0;

    int fds[2];
    if (pipe(fds) < 0) {
        snprintf(err, errlen, "pipe 失敗");
        return false;
    }
    char n_arg[8], p_arg[8];
    snprintf(n_arg, sizeof n_arg, "%d", seats);
    snprintf(p_arg, sizeof p_arg, "%d", listen_port);
    char m_arg[8];
    snprintf(m_arg, sizeof m_arg, "%d", map >= 0 && map < ROOM_MAPS ? map : 0);
    char i_arg[8];
    snprintf(i_arg, sizeof i_arg, "%d", HOST_INTRO_SEC);
    char *argv[16];
    int na = 0;
    argv[na++] = server;
    argv[na++] = "-n";
    argv[na++] = n_arg;
    argv[na++] = "-p";
    argv[na++] = p_arg;
    argv[na++] = "--client";
    argv[na++] = client;
    if (standard)
        argv[na++] = "--standard";
    if (intro) { /* 開局介紹: a longer start countdown, which every zh-gui in the room fills with its intro */
        argv[na++] = "--intro";
        argv[na++] = i_arg;
    }
    argv[na++] = "--room"; /* size and map stay open until 開始: host_set_room */
    argv[na++] = m_arg;
    argv[na] = NULL;

    pid_t child = fork();
    if (child < 0) {
        close(fds[0]);
        close(fds[1]);
        snprintf(err, errlen, "fork 失敗");
        return false;
    }
    if (child == 0) { /* only async-signal-safe calls from here to exec */
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGTERM); /* the window was killed: don't leave the room running */
#endif
        if (have_root && chdir(root) < 0)
            _exit(127);
        dup2(fds[0], STDIN_FILENO);
        int lf = open(logf, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lf >= 0) {
            dup2(lf, STDOUT_FILENO);
            dup2(lf, STDERR_FILENO);
        }
        for (int fd = 3; fd < 1024; fd++) /* not our sockets: the server must not hold them open */
            close(fd);
        execv(server, argv);
        _exit(127);
    }
    close(fds[0]);
    to_server = fds[1];
    fcntl(to_server, F_SETFD, FD_CLOEXEC);
    pid = child;
    port = listen_port;
    started = false;
    hosted = true;
    return true;
}

/* Still running? Collects it if it has exited. */
bool host_alive(void)
{
    if (pid <= 0)
        return false;
    int st;
    if (waitpid(pid, &st, WNOHANG) == pid) {
        pid = -1;
        if (to_server >= 0)
            close(to_server);
        to_server = -1;
        return false;
    }
    return true;
}

bool host_running(void) { return host_alive(); }
bool host_started(void) { return started; }
bool host_was_used(void) { return hosted; }
void host_clear_used(void) { hosted = false; }
int host_port(void) { return port; }

void host_start_match(void)
{
    if (!host_alive() || started)
        return;
    say_server("start\n");
    started = true;
}

void host_set_room(int seats, int map)
{
    if (!host_alive() || started)
        return;
    char line[48];
    snprintf(line, sizeof line, "map %d\nseats %d\n", map, seats);
    say_server(line);
}

void host_stop(void)
{
    if (pid <= 0)
        return;
    say_server("quit\n");
    if (to_server >= 0)
        close(to_server);
    to_server = -1;
    for (int i = 0; i < 20; i++) { /* up to 1 s for it to finish its log */
        if (waitpid(pid, NULL, WNOHANG) == pid) {
            pid = -1;
            return;
        }
        struct timespec ts = {0, 50 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
    pid = -1;
}

/* This machine's LAN addresses (IPv4, not loopback), for "others join at ...". */
/* 觀戰: start zh-replay-gui --watch next to us, in its own session so it outlives this window, then
 * close this one (which leaves the room's seat, if we had one). */
bool spectate_launch(const char *addr, char *err, size_t errlen)
{
    char watcher[600];
    snprintf(watcher, sizeof watcher, "%szh-replay-gui", GetApplicationDirectory());
    if (access(watcher, X_OK) != 0) {
        snprintf(err, errlen, "找不到 %s（先執行 make）", watcher);
        return false;
    }
    char a[96];
    snprintf(a, sizeof a, "%s", addr);
    char *argv[] = {watcher, "--watch", a, NULL};
    pid_t child = fork();
    if (child < 0) {
        snprintf(err, errlen, "fork 失敗");
        return false;
    }
    if (child == 0) { /* only async-signal-safe calls from here to exec */
        setsid();
        for (int fd = 3; fd < 1024; fd++) /* not our sockets: the room must see us leave */
            close(fd);
        execv(watcher, argv);
        _exit(127);
    }
    ui_quit();
    return true;
}

int host_addresses(char out[][16], int max)
{
    struct ifaddrs *ifs;
    if (getifaddrs(&ifs) < 0)
        return 0;
    int n = 0;
    for (struct ifaddrs *i = ifs; i && n < max; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK) ||
            !(i->ifa_flags & IFF_UP))
            continue;
        const struct sockaddr_in *a = (const struct sockaddr_in *)i->ifa_addr;
        inet_ntop(AF_INET, &a->sin_addr, out[n], 16);
        n++;
    }
    freeifaddrs(ifs);
    return n;
}

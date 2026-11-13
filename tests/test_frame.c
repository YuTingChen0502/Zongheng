/* Framing must survive the two classic TCP surprises: a message split across
 * many reads, and several messages arriving in one read. */
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "check.h"
#include "frame.h"

static FrameReader rd; /* 64 KB: keep it off the stack */

static void test_split_byte_by_byte(void)
{
    const uint8_t raw[] = {0x41, 0x00, 0x03, 'a', 'b', 'c', 0x03, 0x00, 0x00};
    uint8_t type;
    const uint8_t *pl;
    uint16_t len;

    frame_reader_init(&rd);
    for (size_t i = 0; i < 5; i++) {
        frame_reader_feed(&rd, &raw[i], 1);
        CHECK(frame_reader_next(&rd, &type, &pl, &len) == 0); /* still incomplete */
    }
    frame_reader_feed(&rd, &raw[5], 1);
    CHECK(frame_reader_next(&rd, &type, &pl, &len) == 1);
    CHECK(type == 0x41 && len == 3 && memcmp(pl, "abc", 3) == 0);

    frame_reader_feed(&rd, &raw[6], 3); /* empty-payload message */
    CHECK(frame_reader_next(&rd, &type, &pl, &len) == 1);
    CHECK(type == 0x03 && len == 0);
    CHECK(frame_reader_next(&rd, &type, &pl, &len) == 0);
}

static void test_socketpair_burst(void)
{
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    enum { N = 200 };
    for (int i = 0; i < N; i++) {
        uint8_t body[8];
        memset(body, i & 0xff, sizeof body);
        CHECK(frame_send(sv[0], (uint8_t)(i & 0x3f), body, (uint16_t)(i % 9)) == 0);
    }
    /* one large message that takes the two-send path */
    static uint8_t big[5000];
    memset(big, 0x5a, sizeof big);
    CHECK(frame_send(sv[0], 0x2d, big, sizeof big) == 0);
    close(sv[0]);

    frame_reader_init(&rd);
    int got = 0, got_big = 0;
    for (;;) {
        uint8_t type;
        const uint8_t *pl;
        uint16_t len;
        while (frame_reader_next(&rd, &type, &pl, &len)) {
            if (got < N) {
                CHECK(type == (got & 0x3f));
                CHECK(len == got % 9);
                for (uint16_t j = 0; j < len; j++)
                    CHECK(pl[j] == (got & 0xff));
                got++;
            } else {
                CHECK(type == 0x2d && len == sizeof big && pl[4999] == 0x5a);
                got_big = 1;
            }
        }
        ssize_t n = frame_reader_fill(&rd, sv[1]);
        CHECK(n >= 0);
        if (n <= 0)
            break;
    }
    CHECK(got == N);
    CHECK(got_big);
    close(sv[1]);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_split_byte_by_byte();
    test_socketpair_burst();
    CHECK_DONE("test_frame");
}

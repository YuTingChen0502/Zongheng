#include <string.h>

#include "check.h"
#include "proto.h"

int main(void)
{
    Cmd in[3], out[MAX_CMDS];
    memset(in, 0, sizeof in);
    in[0].op = CMD_DEPART;
    in[0].u.depart.from = 12;
    in[0].u.depart.count = 300;
    in[0].u.depart.depart_id = 7;
    memset(in[0].u.depart.commit, 0xab, COMMIT_LEN);
    in[1].op = CMD_DEFECT;
    in[2].op = CMD_LINE;
    in[2].u.line.open = 1;
    in[2].u.line.peer = 5;

    uint8_t buf[512];
    int len = proto_encode_tick(buf, sizeof buf, 123456, in, 3);
    CHECK(len == 4 + 1 + (1 + 1 + 2 + 2 + 32) + 1 + (1 + 2));

    uint32_t tick;
    uint8_t n;
    CHECK(proto_decode_tick(buf, (size_t)len, &tick, out, &n, MAX_CMDS) == 0);
    CHECK(tick == 123456 && n == 3);
    CHECK(memcmp(&in[0], &out[0], sizeof(Cmd)) == 0);
    CHECK(out[1].op == CMD_DEFECT);
    CHECK(out[2].u.line.open == 1 && out[2].u.line.peer == 5);

    /* empty tick */
    len = proto_encode_tick(buf, sizeof buf, 9, NULL, 0);
    CHECK(len == 5);
    CHECK(proto_decode_tick(buf, 5, &tick, out, &n, MAX_CMDS) == 0 && n == 0 && tick == 9);

    /* malformed input must be rejected, never crash */
    len = proto_encode_tick(buf, sizeof buf, 1, in, 3);
    for (int cut = 0; cut < len; cut++)
        CHECK(proto_decode_tick(buf, (size_t)cut, &tick, out, &n, MAX_CMDS) == -1);
    buf[len] = 0;
    CHECK(proto_decode_tick(buf, (size_t)len + 1, &tick, out, &n, MAX_CMDS) == -1); /* trailing byte */
    uint8_t bad[] = {0, 0, 0, 1, 1, 0x7f};
    CHECK(proto_decode_tick(bad, sizeof bad, &tick, out, &n, MAX_CMDS) == -1);    /* unknown op */
    uint8_t too_many[] = {0, 0, 0, 1, 200};
    CHECK(proto_decode_tick(too_many, sizeof too_many, &tick, out, &n, MAX_CMDS) == -1);
    CHECK(proto_encode_tick(buf, 4, 1, in, 3) == -1); /* buffer too small */

    CHECK_DONE("test_proto");
}

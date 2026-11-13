#include <stdio.h>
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

    /* join and setup round-trip */
    JoinMsg j = {.version = PROTO_VERSION, .listen_port = 40001}, j2;
    strcpy(j.name, "alice");
    len = proto_encode_join(buf, sizeof buf, &j);
    CHECK(len > 0 && proto_decode_join(buf, (size_t)len, &j2) == 0);
    CHECK(strcmp(j2.name, "alice") == 0 && j2.listen_port == 40001 && j2.version == PROTO_VERSION);

    static SetupMsg su, su2;
    static uint8_t big[8192];
    memset(&su, 0, sizeof su);
    su.you = 2;
    su.nplayers = 3;
    su.preset = PRESET_SHORT;
    su.match_ticks = 80;
    su.seed = 0x0123456789abcdefULL;
    for (int i = 0; i < 3; i++) {
        su.ip[i] = 0x7f000001;
        su.port[i] = (uint16_t)(5000 + i);
        snprintf(su.name[i], sizeof su.name[i], "p%d", i);
    }
    strcpy(su.map_text, "1 2 3\n");
    su.map_len = (uint16_t)strlen(su.map_text);
    len = proto_encode_setup(big, sizeof big, &su);
    CHECK(len > 0 && proto_decode_setup(big, (size_t)len, &su2) == 0);
    CHECK(su2.you == 2 && su2.seed == su.seed && su2.port[2] == 5002 && strcmp(su2.name[1], "p1") == 0);
    CHECK(strcmp(su2.map_text, su.map_text) == 0);
    big[0] = 5; /* you >= nplayers */
    CHECK(proto_decode_setup(big, (size_t)len, &su2) == -1);

    /* disconnect handling (5.7): stall report, inventory, offline announcement */
    uint8_t peer;
    CHECK((len = proto_encode_stall(buf, sizeof buf, 3, 77)) == 5);
    CHECK(proto_decode_stall(buf, (size_t)len, &peer, &tick) == 0 && peer == 3 && tick == 77);
    CHECK(proto_decode_stall(buf, 4, &peer, &tick) == -1);

    static CmdBatch b, b2;
    memset(&b, 0, sizeof b);
    b.peer = 2;
    b.from_tick = 101;
    b.n = 3;
    b.rec[0].tick = 98;
    b.rec[1].tick = 99;
    b.rec[1].ncmd = 2;
    b.rec[1].cmd[0] = in[0];
    b.rec[1].cmd[1] = in[2];
    b.rec[2].tick = 100;
    len = proto_encode_offline(big, sizeof big, &b);
    CHECK(len == 1 + 4 + 1 + 3 * 2 + 5 + (5 + 38 + 3) + 5);
    CHECK(proto_decode_offline(big, (size_t)len, &b2) == 0);
    CHECK(b2.peer == 2 && b2.from_tick == 101 && b2.n == 3 && b2.rec[2].tick == 100);
    CHECK(b2.rec[1].ncmd == 2 && memcmp(&b2.rec[1].cmd[0], &in[0], sizeof(Cmd)) == 0);
    for (int cut = 0; cut < len; cut++)
        CHECK(proto_decode_offline(big, (size_t)cut, &b2) == -1);
    len = proto_encode_inventory(big, sizeof big, &b);
    CHECK(len > 0 && proto_decode_inventory(big, (size_t)len, &b2) == 0 && b2.n == 3 && b2.rec[0].tick == 98);
    big[0] = MAX_P; /* peer out of range */
    CHECK(proto_decode_inventory(big, (size_t)len, &b2) == -1);
    CHECK(proto_encode_inventory(big, 10, &b) == -1); /* buffer too small */

    /* intel cards (R6.6, 5.5): every message type round-trips and rejects truncation */
    {
        static const uint8_t types[] = {MSG_FILE_TAKEN, MSG_CARD_KIND, MSG_CARD_USE, MSG_WATCH_NOTICE,
                                        MSG_DEST_DELIVER, MSG_WATCH_RESULT, MSG_TAP_BEGIN, MSG_NOISE};
        IntelMsg im, back;
        memset(&im, 0, sizeof im);
        im.kind = CARD_TAP;
        im.a = 3;
        im.b = 5;
        im.tick = 1234;
        im.until = 99999;
        im.regions = 0x8000000000000101ULL;
        im.id = 777;
        im.dest = 42;
        im.count = 9;
        im.role = 1;
        for (int i = 0; i < NONCE_LEN; i++)
            im.nonce[i] = (uint8_t)(i * 7);
        uint8_t ib[64];
        for (size_t t = 0; t < sizeof types; t++) {
            int n = proto_encode_intel(ib, sizeof ib, types[t], &im);
            CHECK(n > 0 && proto_decode_intel(ib, (size_t)n, types[t], &back) == 0);
            for (int cut = 0; cut < n; cut++)
                CHECK(proto_decode_intel(ib, (size_t)cut, types[t], &back) == -1);
        }
        int n = proto_encode_intel(ib, sizeof ib, MSG_WATCH_NOTICE, &im);
        CHECK(proto_decode_intel(ib, (size_t)n, MSG_WATCH_NOTICE, &back) == 0 && back.regions == im.regions &&
              back.until == 99999);
        n = proto_encode_intel(ib, sizeof ib, MSG_DEST_DELIVER, &im);
        CHECK(proto_decode_intel(ib, (size_t)n, MSG_DEST_DELIVER, &back) == 0 && back.id == 777 && back.dest == 42 &&
              memcmp(back.nonce, im.nonce, NONCE_LEN) == 0);
        im.kind = 9; /* unknown card kind */
        n = proto_encode_intel(ib, sizeof ib, MSG_CARD_KIND, &im);
        CHECK(proto_decode_intel(ib, (size_t)n, MSG_CARD_KIND, &back) == -1);
        char tt[LINE_TEXT_MAX + 1];
        uint8_t ta, tb;
        n = proto_encode_tap_text(ib, sizeof ib, 1, 2, "一起打 c4");
        CHECK(n > 0 && proto_decode_tap_text(ib, (size_t)n, &ta, &tb, tt, sizeof tt) == 0 && ta == 1 && tb == 2 &&
              strcmp(tt, "一起打 c4") == 0);
    }

    CHECK_DONE("test_proto");
}

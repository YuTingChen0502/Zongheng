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

    /* lobby roster */
    LobbyMsg lo = {.seats = 6, .preset = PRESET_STANDARD, .match_ticks = 1200, .map = 4, .map_max = 8, .n = 2}, lo2;
    strcpy(lo.name[0], "alice");
    strcpy(lo.name[1], "bot2");
    len = proto_encode_lobby(buf, sizeof buf, &lo);
    CHECK(len > 0 && proto_decode_lobby(buf, (size_t)len, &lo2) == 0);
    CHECK(lo2.seats == 6 && lo2.preset == PRESET_STANDARD && lo2.match_ticks == 1200 && lo2.n == 2 &&
          lo2.map == 4 && lo2.map_max == 8);
    CHECK(strcmp(lo2.name[0], "alice") == 0 && strcmp(lo2.name[1], "bot2") == 0);
    CHECK(proto_decode_lobby(buf, (size_t)len - 1, &lo2) == -1); /* cut short */
    buf[8] = MAX_P + 1;                                            /* too many names */
    CHECK(proto_decode_lobby(buf, (size_t)len, &lo2) == -1);

    static SetupMsg su, su2;
    static uint8_t big[8192];
    memset(&su, 0, sizeof su);
    su.you = 2;
    su.nplayers = 3;
    su.preset = PRESET_SHORT;
    su.match_ticks = 80;
    su.seed = 0x0123456789abcdefULL;
    su.epoch = 2; /* third mesh round (5.6 step 7) */
    for (int i = 0; i < 3; i++) {
        su.ip[i] = 0x7f000001;
        su.port[i] = (uint16_t)(5000 + i);
        snprintf(su.name[i], sizeof su.name[i], "p%d", i);
    }
    strcpy(su.map_text, "1 2 3\n");
    su.map_len = (uint16_t)strlen(su.map_text);
    len = proto_encode_setup(big, sizeof big, &su);
    CHECK(len > 0 && proto_decode_setup(big, (size_t)len, &su2) == 0);
    CHECK(su2.you == 2 && su2.seed == su.seed && su2.epoch == 2 && su2.port[2] == 5002 && strcmp(su2.name[1], "p1") == 0);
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
            int ilen = proto_encode_intel(ib, sizeof ib, types[t], &im);
            CHECK(ilen > 0 && proto_decode_intel(ib, (size_t)ilen, types[t], &back) == 0);
            for (int cut = 0; cut < ilen; cut++)
                CHECK(proto_decode_intel(ib, (size_t)cut, types[t], &back) == -1);
        }
        int wn = proto_encode_intel(ib, sizeof ib, MSG_WATCH_NOTICE, &im);
        CHECK(proto_decode_intel(ib, (size_t)wn, MSG_WATCH_NOTICE, &back) == 0 && back.regions == im.regions &&
              back.until == 99999);
        wn = proto_encode_intel(ib, sizeof ib, MSG_DEST_DELIVER, &im);
        CHECK(proto_decode_intel(ib, (size_t)wn, MSG_DEST_DELIVER, &back) == 0 && back.id == 777 && back.dest == 42 &&
              memcmp(back.nonce, im.nonce, NONCE_LEN) == 0);
        im.kind = 9; /* unknown card kind */
        wn = proto_encode_intel(ib, sizeof ib, MSG_CARD_KIND, &im);
        CHECK(proto_decode_intel(ib, (size_t)wn, MSG_CARD_KIND, &back) == -1);
        char tt[LINE_TEXT_MAX + 1];
        uint8_t ta, tb;
        wn = proto_encode_tap_text(ib, sizeof ib, 1, 2, "一起打 c4");
        CHECK(wn > 0 && proto_decode_tap_text(ib, (size_t)wn, &ta, &tb, tt, sizeof tt) == 0 && ta == 1 && tb == 2 &&
              strcmp(tt, "一起打 c4") == 0);
    }

    /* rejoin (P1): welcome / announcement round-trips, exact length only */
    {
        RejoinMsg rj = {3, 140, 0x7f000001u, 40123, 0xFFFFFFFEu}, rb;
        uint8_t rbuf[32];
        CHECK(proto_encode_rejoin(rbuf, sizeof rbuf, &rj) == 15);
        CHECK(proto_decode_rejoin(rbuf, 15, &rb) == 0);
        CHECK(rb.peer == 3 && rb.from_tick == 140 && rb.ip == 0x7f000001u && rb.port == 40123 &&
              rb.now_tick == 0xFFFFFFFEu);
        CHECK(proto_decode_rejoin(rbuf, 14, &rb) == -1);
        CHECK(proto_decode_rejoin(rbuf, 16, &rb) == -1);
        CHECK(proto_encode_rejoin(rbuf, 14, &rj) == -1);
    }

    /* command-log records: the file's format, also what MSG_CMD_LOG carries */
    {
        uint8_t rec[1100], pay[1024];
        int pl = proto_encode_tick(pay, sizeof pay, 77, in, 3);
        int rl = proto_encode_log_rec(rec, sizeof rec, 77, 2, pay, (uint16_t)pl);
        CHECK(rl == LOG_REC_HDR + pl);
        uint32_t lt;
        uint8_t lp;
        const uint8_t *lpay;
        uint16_t lplen;
        CHECK(proto_decode_log_rec(rec, (size_t)rl, &lt, &lp, &lpay, &lplen) == rl);
        CHECK(lt == 77 && lp == 2 && lplen == pl && memcmp(lpay, pay, (size_t)pl) == 0);
        for (int cut = 0; cut < rl; cut++)
            CHECK(proto_decode_log_rec(rec, (size_t)cut, &lt, &lp, &lpay, &lplen) == -1);
        rl = proto_encode_log_rec(rec, sizeof rec, 90, LOG_ONLINE | 5, NULL, 0);
        CHECK(rl == LOG_REC_HDR && proto_decode_log_rec(rec, (size_t)rl, &lt, &lp, &lpay, &lplen) == rl);
        CHECK(lt == 90 && lp == (LOG_ONLINE | 5) && lplen == 0);
        CHECK(proto_encode_log_rec(rec, LOG_REC_HDR, 1, LOG_OFFLINE | 1, NULL, 0) == LOG_REC_HDR);
        CHECK(proto_encode_log_rec(rec, LOG_REC_HDR - 1, 1, LOG_OFFLINE | 1, NULL, 0) == -1);
    }

    /* MSG_CMD_LOG chunks: a long history goes out in frames of whole records (<= 64 KB each) */
    {
        enum { NREC = 20000 };
        static uint8_t hist[NREC * 64];
        static uint32_t want_tick[NREC];
        static uint8_t want_player[NREC];
        static uint16_t want_len[NREC];
        size_t hlen = 0;
        for (int i = 0; i < NREC; i++) {
            uint8_t pay[64];
            int k = i % 4 == 3 ? 1 : (i % 3); /* 0..2 commands: varying record sizes */
            int pl = proto_encode_tick(pay, sizeof pay, (uint32_t)(i / 4), in + 1, (uint8_t)k);
            int rl = proto_encode_log_rec(hist + hlen, sizeof hist - hlen, (uint32_t)(i / 4), (uint8_t)(i % 4), pay,
                                          (uint16_t)pl);
            CHECK(rl > 0);
            want_tick[i] = (uint32_t)(i / 4);
            want_player[i] = (uint8_t)(i % 4);
            want_len[i] = (uint16_t)pl;
            hlen += (size_t)rl;
        }
        CHECK(hlen > 3 * (size_t)65535);
        size_t off = 0;
        int chunks = 0, got = 0, whole = 1;
        while (off < hlen) {
            size_t end = proto_log_chunk(hist, hlen, off, 65535);
            CHECK(end > off && end - off <= 65535);
            if (end <= off)
                break;
            chunks++;
            size_t pos = off;
            while (pos < end) {
                uint32_t lt;
                uint8_t lp;
                const uint8_t *lpay;
                uint16_t lplen;
                int used = proto_decode_log_rec(hist + pos, end - pos, &lt, &lp, &lpay, &lplen);
                if (used < 0) {
                    whole = 0;
                    break;
                }
                if (got < NREC && (lt != want_tick[got] || lp != want_player[got] || lplen != want_len[got]))
                    whole = 0;
                uint8_t again[64]; /* the payload this record was built from (see the loop above) */
                int k = got % 4 == 3 ? 1 : (got % 3);
                int al = proto_encode_tick(again, sizeof again, (uint32_t)(got / 4), in + 1, (uint8_t)k);
                if (got < NREC && (al != lplen || memcmp(again, lpay, (size_t)al) != 0))
                    whole = 0;
                got++;
                pos += (size_t)used;
            }
            off = end;
        }
        CHECK(whole && got == NREC && chunks >= 3);
        CHECK(proto_log_chunk(hist, hlen, hlen, 65535) == hlen);       /* nothing left */
        CHECK(proto_log_chunk(hist, 5, 0, 65535) == 0);                /* truncated record */
        CHECK(proto_log_chunk(hist, hlen, 0, LOG_REC_HDR - 1) == 0);   /* record larger than cap */
    }

    CHECK_DONE("test_proto");
}

/* Parameter files (params.h): format -> parse round trip, and the errors parse reports. */
#include <string.h>

#include "check.h"
#include "params.h"

int main(void)
{
    char buf[4096], err[128];
    Params a, b;

    /* round trip: every preset value survives format -> parse */
    params_short(&a, 4);
    a.march_ticks = 5;           /* 1.25 s */
    a.territory_centi = 125;     /* 1.25 points */
    CHECK(params_format(&a, buf, sizeof buf) > 0);
    params_standard(&b, 4);
    CHECK(params_parse(&b, buf, err, sizeof err) == 0);
    for (int i = 0; i < params_nfields; i++)
        CHECK(params_get(&a, &params_fields[i]) == params_get(&b, &params_fields[i]));
    CHECK(b.players == 4 && b.cmd_delay == a.cmd_delay); /* not in the file: untouched */

    /* the standard preset is inside every range too */
    params_standard(&a, 8);
    params_format(&a, buf, sizeof buf);
    params_short(&b, 8);
    CHECK(params_parse(&b, buf, err, sizeof err) == 0);
    for (int i = 0; i < params_nfields; i++)
        CHECK(params_get(&a, &params_fields[i]) == params_get(&b, &params_fields[i]));

    /* partial file, comments, blank lines */
    params_short(&b, 4);
    CHECK(params_parse(&b, "# note\n\n  march_ticks = 0.5   # fast\nrecruit_units=7\n", err, sizeof err) == 0);
    CHECK(b.march_ticks == 2 && b.recruit_units == 7);

    /* errors leave the params unchanged */
    params_short(&b, 4);
    Params before = b;
    CHECK(params_parse(&b, "march_ticks = 1\nbogus = 3\n", err, sizeof err) < 0);
    CHECK(strstr(err, "bogus") != NULL);
    CHECK(memcmp(&b, &before, sizeof b) == 0);
    CHECK(params_parse(&b, "march_ticks = 0.3\n", err, sizeof err) < 0);   /* not a whole tick */
    CHECK(params_parse(&b, "march_ticks = 0\n", err, sizeof err) < 0);     /* below min */
    CHECK(params_parse(&b, "noise_pct = 101\n", err, sizeof err) < 0);     /* above max */
    CHECK(params_parse(&b, "recruit_units = 1.5\n", err, sizeof err) < 0); /* count with decimals */
    CHECK(params_parse(&b, "recruit_units = x\n", err, sizeof err) < 0);
    CHECK(params_parse(&b, "recruit_units 3\n", err, sizeof err) < 0);
    CHECK(params_parse(&b, "recruit_units = 3 4\n", err, sizeof err) < 0);
    CHECK(memcmp(&b, &before, sizeof b) == 0);

    /* set clamps */
    params_set(&b, &params_fields[0], -5);
    CHECK(params_get(&b, &params_fields[0]) == params_fields[0].min);

    char v[32];
    b.march_ticks = 6;
    params_value_text(&b, &params_fields[0], v, sizeof v);
    CHECK(!strcmp(v, "1.50"));
    CHECK_DONE("test_params");
}

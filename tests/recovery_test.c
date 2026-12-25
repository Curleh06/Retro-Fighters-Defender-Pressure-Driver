#include <stdio.h>
#include <stdlib.h>
#include "recovery.h"
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"failed at %d: %s\n",__LINE__,#x); exit(1); } } while (0)
int main(void)
{
    RF_RECOVERY r = {0};
    RF_ACTION a;
    uint64_t now = 1000;
    unsigned i, resets=0, releases=0;
    for (i=0; i<500; ++i) {
        a=rf_failed(&r,now);
        REQUIRE(!a.reset_port && !a.release && !a.delay_ms);
        now += 1000;
        if (i & 1) rf_received(&r);
        else rf_quiet(&r);
    }
    /* Simulate hard errors at the driver's actual retry intervals. */
    uint64_t start=now;
    for (i=0; i<400; ++i) {
        a=rf_failed(&r,now);
        REQUIRE(a.delay_ms <= 500);
        if (a.release) {
            ++releases;
            REQUIRE(now-start >= 200 && now-start < 550);
        }
        if (a.reset_port) {
            ++resets;
            REQUIRE(releases==1 && now-start >= 1500 && now-start < 2050);
        }
        now += a.delay_ms + 1;
    }
    REQUIRE(resets==1 && releases==1);
    /* A handful of successes separated by new failures is still one fault. */
    for (i=0; i<119; ++i) rf_received(&r);
    for (i=0; i<30; ++i) {
        now+=500;
        REQUIRE(!rf_failed(&r,now).reset_port);
    }
    for (i=0; i<120; ++i) rf_received(&r);
    for (i=0; i<12; ++i) { now+=500; resets+=rf_failed(&r,now).reset_port; }
    REQUIRE(resets==2);
    for (i=0; i<120; ++i) rf_received(&r);
    for (i=0; i<60; ++i) { now+=500; REQUIRE(!rf_failed(&r,now).reset_port); }
    rf_quiet(&r);
    REQUIRE(!rf_failed(&r,now+90000).reset_port);
    puts("USB recovery policy passed: silence, intermittent errors, release, backoff, single reset, rearm and cooldown.");
    return 0;
}

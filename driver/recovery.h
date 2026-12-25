/* Per-receiver recovery policy, shared with the hardware-free tests.
 * A timeout is silence, not a failed transfer. Only the read worker owns this.
 */
#ifndef RF_RECOVERY_H
#define RF_RECOVERY_H
#include <stdint.h>

typedef struct RF_RECOVERY {
    uint64_t fault_since, last_port;
    unsigned failures, healthy;
    int port_used, neutral;
} RF_RECOVERY;

typedef struct RF_ACTION {
    unsigned delay_ms;
    int release, reset_port;
} RF_ACTION;

static inline void rf_quiet(RF_RECOVERY *r)
{
    r->failures = r->healthy = 0;
}

static inline void rf_received(RF_RECOVERY *r)
{
    r->failures = 0;
    r->neutral = 0;
    if (r->healthy < 120) ++r->healthy;
    /* A stray report or a brief reconnect must not start a reset loop. */
    if (r->healthy >= 120) r->port_used = 0;
}

static inline RF_ACTION rf_failed(RF_RECOVERY *r, uint64_t now)
{
    RF_ACTION a = {0};
    r->healthy = 0;
    if (!r->failures) r->fault_since = now;
    if (r->failures < 16) ++r->failures;
    if (r->failures > 1)
        a.delay_ms = r->failures < 8 ? 8u << (r->failures - 2) : 500u;
    if (!r->neutral && r->failures >= 4 && now - r->fault_since >= 200) {
        r->neutral = 1;
        a.release = 1;
    }
    if (!r->port_used && r->failures >= 8 && now - r->fault_since >= 1500 &&
        (!r->last_port || now - r->last_port >= 60000)) {
        a.reset_port = 1;
        a.delay_ms = 0;
        r->port_used = 1;
        r->last_port = now;
    }
    return a;
}
#endif

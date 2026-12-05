#ifndef WIFI_AP_H
#define WIFI_AP_H

#include <stdint.h>

void wifi_ap_create(void);
void wifi_ap_received(const uint8_t *frame, unsigned size);

#if defined(WIFI_AP_STA_LINK) && defined(WIFI_RATE_TEST)
struct wifi_ap_queue_stats {
    unsigned buffered;
    unsigned while_dozing;
    unsigned full;
    unsigned peak;
    unsigned deferred;
    unsigned retry_drops;
    unsigned extra_recovered;
    unsigned icmp_prepared;
    unsigned max_age_ms;
    unsigned protected_rx;
    unsigned rejected_rx;
    unsigned replay_rejected;
    unsigned mic_rejected;
    unsigned mac_confirmed;
    unsigned pending;
};

void wifi_ap_reset_queue_stats(void);
const struct wifi_ap_queue_stats *wifi_ap_get_queue_stats(void);
#endif

#endif

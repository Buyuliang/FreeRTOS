#ifndef WIFI_STATION_H
#define WIFI_STATION_H

#include <stdbool.h>
#include <stdint.h>

void wifi_station_create(void);
void wifi_station_received(const uint8_t *frame, unsigned bytes);
bool wifi_station_provision(void);
void wifi_station_start(void);
void wifi_station_service(void);
void wifi_station_configure_interface(void);

#endif

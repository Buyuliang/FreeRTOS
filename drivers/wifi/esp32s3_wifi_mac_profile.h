#ifndef ESP32S3_WIFI_MAC_PROFILE_H
#define ESP32S3_WIFI_MAC_PROFILE_H

#include <stdint.h>

struct wifi_register_setting { uint32_t reg; uint32_t value; };

/* 20 MHz receive settings measured on the ESP32-S3 v0.2 test board. */
static const struct wifi_register_setting receive_mac_settings[] = {
    {0x60033068u, 0xffffffffu},
    {0x6003306cu, 0x0000ffffu},
    {0x600330d8u, 0x00007045u},
    {0x600330dcu, 0x00007045u},
    {0x600330e0u, 0x00007045u},
    {0x600330e4u, 0x0000f0e0u},
    {0x60033100u, 0x05000000u},
    {0x60033104u, 0x05000000u},
    {0x60033108u, 0x00000000u},
    {0x6003310cu, 0x00000000u},
    {0x60033114u, 0x0000000fu},
    {0x60033118u, 0x81b00000u},
    {0x6003311cu, 0x00003f7eu},
    {0x60033120u, 0x00023006u},
    {0x60033124u, 0x00023006u},
    {0x60033128u, 0x00023006u},
    {0x6003312cu, 0x0002301cu},
    {0x60033130u, 0x0002301cu},
    {0x60033134u, 0x00023011u},
    {0x6003313cu, 0x00000608u},
    {0x60033c24u, 0x0000003cu},
    {0x60033c34u, 0x19a879e0u},
    {0x60033c54u, 0xffff0fffu},
    {0x60033c78u, 0x00000003u},
    {0x60033c94u, 0x00000040u},
    {0x60035028u, 0x98000000u},
    {0x60035058u, 0x00006fe4u},
};

#endif

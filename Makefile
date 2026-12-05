# Minimal ESP32-S3 FreeRTOS firmware.
TC      ?= tools/xtensa-esp-elf/bin
ESPTOOL ?= tools/esptool-venv/bin/esptool
PORT    ?= /dev/ttyACM0
CC      := $(TC)/xtensa-esp32s3-elf-gcc
SIZE    := $(TC)/xtensa-esp32s3-elf-size
OUT     := build
BOARD   := port/esp32s3

SOURCES := app/main.c drivers/uart0.c \
           $(BOARD)/board.c $(BOARD)/port.c $(BOARD)/start.S $(BOARD)/portasm.S \
           $(BOARD)/libc_min.c \
           freertos/tasks.c freertos/list.c

WIFI_RX_SOURCES := drivers/wifi/esp32s3_wifi_rx.c drivers/wifi/esp32s3_wifi_phy.c \
                   net/wifi/wifi_beacon.c
WIFI_LINK_SOURCES := $(WIFI_RX_SOURCES) drivers/wifi/esp32s3_wifi_tx.c \
                     net/wifi/wifi_wpa2.c
WIFI_CRYPTO_SOURCES := net/wifi/wifi_sha1.c net/wifi/wifi_aes.c net/wifi/wifi_ccmp.c

ifeq ($(WIFI_AP_STA),1)
  WIFI_AP_CHANNEL ?= 4
  OUT := build/wifi-ap-sta-ch$(WIFI_AP_CHANNEL)
  WIFI_CPPFLAGS := -DWIFI_AP_LINK -DWIFI_STA_LINK -DWIFI_AP_STA_LINK -DWIFI_AP_CHANNEL=$(WIFI_AP_CHANNEL)
  SOURCES += app/wifi_ap.c app/wifi_station.c $(WIFI_LINK_SOURCES) \
             net/wifi/wifi_wpa2_ap.c $(WIFI_CRYPTO_SOURCES) \
             net/ipv4/wifi_ap_ipv4.c net/ipv4/wifi_ipv4.c
else ifeq ($(WIFI_AP),1)
  WIFI_AP_CHANNEL ?= 1
  OUT := build/wifi-ap
  ifneq ($(WIFI_AP_CHANNEL),1)
    OUT := $(OUT)-ch$(WIFI_AP_CHANNEL)
  endif
  WIFI_CPPFLAGS := -DWIFI_AP_LINK -DWIFI_AP_CHANNEL=$(WIFI_AP_CHANNEL)
  SOURCES += app/wifi_ap.c $(WIFI_LINK_SOURCES) net/wifi/wifi_wpa2_ap.c \
             $(WIFI_CRYPTO_SOURCES) net/ipv4/wifi_ap_ipv4.c
else ifeq ($(WIFI_STA),1)
  OUT := build/wifi-sta
  WIFI_CPPFLAGS := -DWIFI_STA_LINK
  SOURCES += app/wifi_station.c $(WIFI_LINK_SOURCES) $(WIFI_CRYPTO_SOURCES) \
             net/ipv4/wifi_ipv4.c
else ifeq ($(WIFI_RX),1)
  OUT := build/wifi-rx
  WIFI_CPPFLAGS := -DWIFI_RX_PROBE
  SOURCES += app/wifi_rx_probe.c $(WIFI_RX_SOURCES)
endif

ifeq ($(WIFI_UART0),1)
  ifneq ($(filter 1,$(WIFI_AP) $(WIFI_STA) $(WIFI_AP_STA)),)
    OUT := $(OUT)-uart0
    WIFI_CPPFLAGS += -DWIFI_CONSOLE_UART0
  endif
endif

ifeq ($(WIFI_RATE_TEST),1)
  OUT := $(OUT)-rate
  WIFI_CPPFLAGS += -DWIFI_RATE_TEST
endif

OBJECTS := $(addprefix $(OUT)/,$(addsuffix .o,$(SOURCES)))

CPPFLAGS := -I$(BOARD) -Iapp -Ifreertos/include -Idrivers -Idrivers/wifi \
            -Inet/wifi -Inet/ipv4 $(WIFI_CPPFLAGS)
CFLAGS   := -mabi=call0 -mtext-section-literals -Os -ffreestanding -fno-builtin \
            -ffunction-sections -fdata-sections -Wall -Wextra -MMD -MP
LDFLAGS  := -mabi=call0 -nostdlib -nostartfiles -Wl,--gc-sections,-Map=$(OUT)/app.map \
            -T$(BOARD)/bare.ld
IMGFLAGS := --flash-mode dio --flash-freq 40m --flash-size 16MB

ifeq ($(V),1)
  Q :=
else
  Q := @
endif

.DELETE_ON_ERROR:
.PHONY: all flash clean
all: $(OUT)/app.bin

$(OUT)/%.c.o: %.c Makefile
	@mkdir -p $(@D)
	@echo "  CC   $<"
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(OUT)/%.S.o: %.S Makefile
	@mkdir -p $(@D)
	@echo "  AS   $<"
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(OUT)/app.elf: $(OBJECTS) $(BOARD)/bare.ld
	@echo "  LD   $@"
	$(Q)$(CC) $(LDFLAGS) $(OBJECTS) -o $@
	$(Q)$(SIZE) $@

$(OUT)/app.bin: $(OUT)/app.elf
	$(Q)$(ESPTOOL) --chip esp32s3 elf2image $(IMGFLAGS) --output $@ $<

flash: $(OUT)/app.bin
	$(ESPTOOL) --chip esp32s3 --port "$(PORT)" write-flash 0x0 $<

clean:
	rm -rf -- "$(OUT)"

-include $(OBJECTS:.o=.d)

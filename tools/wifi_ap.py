#!/usr/bin/env python3
"""Start the pure-source WPA2 hotspot over the firmware's serial console."""

from argparse import ArgumentParser
from getpass import getpass
from hashlib import pbkdf2_hmac
from secrets import token_bytes
from time import monotonic

from esptool.reset import HardReset
from serial import Serial, SerialException



def configure(port, password, station_request=None):
    pmk = pbkdf2_hmac("sha1", password, b"ESP32-Xtensa-AP", 4096, 32)
    port.reset_input_buffer()
    HardReset(port)()
    if station_request is not None:
        deadline = monotonic() + 10
        while monotonic() < deadline:
            line = port.readline().decode(errors="replace").strip()
            if line == "LAB_PURE_PROVISION_READY":
                port.write(station_request)
                break
        else:
            raise TimeoutError("The STA/AP firmware did not request station provisioning")
    deadline = monotonic() + 14
    while monotonic() < deadline:
        line = port.readline().decode(errors="replace").strip()
        if line == "WIFI_AP_PROVISION_READY":
            port.write(b"WAP1" + pmk + token_bytes(48))
            break
    else:
        raise TimeoutError("The AP firmware did not request provisioning")

    deadline = monotonic() + 10
    while monotonic() < deadline:
        line = port.readline().decode(errors="replace").strip()
        if line.startswith("WIFI_AP_READY "):
            print(line)
            break
        if line == "WIFI_AP_START_FAILED":
            raise RuntimeError("The access point did not start")
    else:
        raise TimeoutError("The access point did not report startup")

    if station_request is not None:
        deadline = monotonic() + 28
        while monotonic() < deadline:
            line = port.readline().decode(errors="replace").strip()
            if line.startswith("WIFI_STA_DHCP_BOUND "):
                print(line)
                return
            if line == "WIFI_STA_TEST_DONE":
                break
        raise TimeoutError("The upstream station did not obtain a DHCP lease")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("port", help="ESP32-S3 USB Serial/JTAG or UART0 bridge port")
    parser.add_argument("--sta-ssid", default="Focalcrest-IoT", help="Upstream SSID for a STA/AP build")
    parser.add_argument("--sta-bssid", help="Upstream BSSID for a STA/AP build")
    args = parser.parse_args()
    try:
        password = getpass("AP password: ").encode("ascii")
        if not 8 <= len(password) <= 63:
            parser.error("Enter an 8–63 character WPA2 passphrase")
        station_request = None
        if args.sta_bssid:
            from wifi_join import provision_request

            ssid = args.sta_ssid.encode("utf-8")
            bssid = bytes.fromhex(args.sta_bssid.replace(":", ""))
            if not 1 <= len(ssid) <= 32 or len(bssid) != 6 or bssid[0] & 1:
                parser.error("Enter a valid upstream SSID and unicast BSSID")
            upstream_password = getpass("Upstream WPA2 password: ").encode("ascii")
            if not 8 <= len(upstream_password) <= 63:
                parser.error("Enter an 8–63 character upstream WPA2 passphrase")
            station_request = provision_request(ssid, bssid, upstream_password)
        port = Serial(baudrate=115200, timeout=0.2, write_timeout=2, exclusive=True)
        port.port = args.port
        port.dtr = False
        port.rts = False
        with port:
            configure(port, password, station_request)
    except (ValueError, SerialException, TimeoutError, RuntimeError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()

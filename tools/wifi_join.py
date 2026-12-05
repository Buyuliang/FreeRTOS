#!/usr/bin/env python3
"""Provision a station running the standalone WIFI_STA firmware over serial."""

from argparse import ArgumentParser
from getpass import getpass
from hashlib import pbkdf2_hmac
from secrets import token_bytes
from struct import pack
from time import monotonic

from esptool.reset import HardReset
from serial import Serial, SerialException


def provision_request(ssid, bssid, password):
    pmk = pbkdf2_hmac("sha1", password, ssid, 4096, 32)
    return pack("4s6sB32s32s32s", b"WKEY", bssid, len(ssid), ssid, pmk, token_bytes(32))


def configure(port, ssid, bssid, password):
    request = provision_request(ssid, bssid, password)
    port.reset_input_buffer()
    HardReset(port)()
    deadline = monotonic() + 10
    while monotonic() < deadline:
        line = port.readline().decode(errors="replace").strip()
        if line == "LAB_PURE_PROVISION_READY":
            port.write(request)
            break
    else:
        raise TimeoutError("The station firmware did not request provisioning")

    deadline = monotonic() + 31
    lease = False
    while monotonic() < deadline:
        line = port.readline().decode(errors="replace").strip()
        if not line.startswith("WIFI_STA_"):
            continue
        print(line)
        if line.startswith("WIFI_STA_DHCP_BOUND "):
            lease = True
        elif line.endswith(("_FAILED", "_NOT_ESTABLISHED", "_DISCONNECTED")):
            raise RuntimeError("The station trial did not complete WPA2 and DHCP")
        elif line == "WIFI_STA_TEST_DONE":
            if lease:
                return
            break
    raise TimeoutError("No DHCP lease was reported")


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("port", help="ESP32-S3 USB Serial/JTAG or UART0 bridge port")
    parser.add_argument("--ssid", default="Focalcrest-IoT")
    parser.add_argument("--bssid", default="b2:f8:ff:90:82:f2")
    args = parser.parse_args()
    ssid = args.ssid.encode("utf-8")
    try:
        bssid = bytes.fromhex(args.bssid.replace(":", ""))
        if not 1 <= len(ssid) <= 32 or len(bssid) != 6 or bssid[0] & 1:
            parser.error("Enter a valid SSID and unicast BSSID")
        password = getpass("Wi-Fi password: ").encode("ascii")
        if not 8 <= len(password) <= 63:
            parser.error("Enter an 8–63 character WPA2 passphrase")
        port = Serial(baudrate=115200, timeout=0.2, write_timeout=2, exclusive=True)
        port.port = args.port
        port.dtr = False
        port.rts = False
        with port:
            configure(port, ssid, bssid, password)
    except (ValueError, SerialException, TimeoutError, RuntimeError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()

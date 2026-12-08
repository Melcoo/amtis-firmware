#!/usr/bin/env python3
"""Deterministic generator for the frozen AMTIS Phase 1 contracts.

Standard library only, no network, no timestamps/randomness/locale dependence.
Writes only:
  - contracts/telemetry_v2_vectors.json  (computed golden vectors)
  - contracts/CONTRACT_SHA256.txt        (SHA-256 manifest over JSON + markdown)

contracts/api_ingestion_contract.md is hand-authored and must already exist.
All outputs are UTF-8 with Unix LF line endings (asserted byte-level).
Runnable from any cwd; paths resolve from __file__.
"""

import hashlib
import hmac
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CONTRACTS = ROOT / "contracts"
JSON_PATH = CONTRACTS / "telemetry_v2_vectors.json"
MD_PATH = CONTRACTS / "api_ingestion_contract.md"
MANIFEST_PATH = CONTRACTS / "CONTRACT_SHA256.txt"

DEVICE_MAC_HEX = "90da724ae310"
DEVICE_MAC = bytes.fromhex(DEVICE_MAC_HEX)
DEVICE_ID = "90:DA:72:4A:E3:10"
FW_GIT_HASH = int("e578f4d6", 16)
NOMINAL_UNIX_MS = 1767225600000  # 2026-01-01T00:00:00Z
HMAC_KEY_HEX = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
HMAC_KEY = bytes.fromhex(HMAC_KEY_HEX)

U16_MAX = 65535
FULL_TURN_E5 = 36000000


def crc16_ccitt_false(data: bytes) -> int:
    if not data:
        return 0xFFFF
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def seal_block(block: bytes) -> bytes:
    """CRC over bytes 0..29, stored little-endian at 30..31."""
    assert len(block) == 32
    crc = crc16_ccitt_false(block[:30])
    return block[:30] + struct.pack("<H", crc)


def hacc_mm_to_cm(hacc_mm: int) -> int:
    return min(hacc_mm // 10, U16_MAX)


def gspeed_mms_to_cms(gspeed_mms: int) -> int:
    if gspeed_mms <= 0:
        return 0
    return min(gspeed_mms // 10, U16_MAX)


def headmot_e5_to_cdeg(headmot_e5: int) -> int:
    return (headmot_e5 % FULL_TURN_E5) // 1000


def pdop_clamped(pdop_c: int) -> int:
    return min(pdop_c, U16_MAX)


def pack_fix_flags(gnss_fix_ok: int, diff_soln: int, head_veh_valid: int, fix_type: int) -> int:
    flags = 0
    if gnss_fix_ok:
        flags |= 0x01
    if diff_soln:
        flags |= 0x02
    if head_veh_valid:
        flags |= 0x04
    flags |= (fix_type << 3) & 0x38
    return flags & 0x3F


def fletcher(data: bytes) -> tuple:
    ck_a = 0
    ck_b = 0
    for byte in data:
        ck_a = (ck_a + byte) & 0xFF
        ck_b = (ck_b + ck_a) & 0xFF
    return ck_a, ck_b


def ubx_frame(msg_class: int, msg_id: int, payload: bytes) -> tuple:
    header = bytes([0xB5, 0x62, msg_class, msg_id]) + struct.pack("<H", len(payload))
    ck_a, ck_b = fletcher(header[2:] + payload)
    return header + payload + bytes([ck_a, ck_b]), ck_a, ck_b


def build_crc_vectors() -> list:
    return [
        {"name": "empty", "input_hex": "", "expected": 65535},
        {"name": "check_123456789", "input_ascii": "123456789", "expected": 10673},
        {"name": "zeros_30", "input_hex": "00" * 30, "expected": crc16_ccitt_false(bytes(30))},
        {"name": "ff_30", "input_hex": "ff" * 30, "expected": crc16_ccitt_false(b"\xff" * 30)},
    ]


def build_header_vector() -> dict:
    raw = struct.pack(
        "<4sBB6sIQIbbH",
        b"AMTS", 2, 32, DEVICE_MAC, 7, NOMINAL_UNIX_MS, FW_GIT_HASH, 34, 0, 0,
    )
    sealed = seal_block(raw)
    return {
        "name": "part_header_timisoara",
        "magic": "AMTS",
        "schema_ver": 2,
        "record_size": 32,
        "device_mac_hex": DEVICE_MAC_HEX,
        "boot_count": 7,
        "start_unix_ms": NOMINAL_UNIX_MS,
        "fw_git_hash": FW_GIT_HASH,
        "boot_temp_c": 34,
        "max_temp_c": 0,
        "raw_hex": sealed.hex(),
        "crc16_hex": struct.pack("<H", crc16_ccitt_false(sealed[:30])).hex(),
    }


TELEMETRY_INPUTS = [
    {
        "name": "timisoara_nominal_3d",
        "unix_ms": 1767225600000, "lat_e7": 457489000, "lon_e7": 212087000,
        "alt_mm": 85000, "gSpeed_mms": 12340, "headMot_e5": 9000000,
        "hAcc_mm": 1500, "pDOP_c": 123, "fixType": 3,
        "gnssFixOK": 1, "diffSoln": 0, "headVehValid": 1, "sats": 12,
    },
    {
        "name": "negative_altitude_and_high_heading",
        "unix_ms": 1767225600100, "lat_e7": 457000000, "lon_e7": 212000000,
        "alt_mm": -15000, "gSpeed_mms": 5000, "headMot_e5": 35999000,
        "hAcc_mm": 2500, "pDOP_c": 150, "fixType": 3,
        "gnssFixOK": 1, "diffSoln": 1, "headVehValid": 1, "sats": 11,
    },
    {
        "name": "saturation_and_heading_wrap_negative",
        "unix_ms": 1767225600200, "lat_e7": 0, "lon_e7": 0,
        "alt_mm": 0, "gSpeed_mms": -12345, "headMot_e5": -1000000,
        "hAcc_mm": 4294967295, "pDOP_c": 70000, "fixType": 2,
        "gnssFixOK": 1, "diffSoln": 0, "headVehValid": 0, "sats": 5,
    },
    {
        "name": "invalid_no_fix",
        "unix_ms": 1767225600300, "lat_e7": 0, "lon_e7": 0,
        "alt_mm": 0, "gSpeed_mms": 0, "headMot_e5": 0,
        "hAcc_mm": 0, "pDOP_c": 0, "fixType": 0,
        "gnssFixOK": 0, "diffSoln": 0, "headVehValid": 0, "sats": 0,
    },
]


def build_telemetry_vectors() -> list:
    vectors = []
    for case in TELEMETRY_INPUTS:
        inputs = {k: v for k, v in case.items() if k != "name"}
        expected = {
            "speed_cms": gspeed_mms_to_cms(inputs["gSpeed_mms"]),
            "heading_cdeg": headmot_e5_to_cdeg(inputs["headMot_e5"]),
            "hacc_cm": hacc_mm_to_cm(inputs["hAcc_mm"]),
            "pdop_c": pdop_clamped(inputs["pDOP_c"]),
            "fix_flags": pack_fix_flags(
                inputs["gnssFixOK"], inputs["diffSoln"],
                inputs["headVehValid"], inputs["fixType"],
            ),
        }
        raw = struct.pack(
            "<QiiiHHHHBBH",
            inputs["unix_ms"], inputs["lat_e7"], inputs["lon_e7"], inputs["alt_mm"],
            expected["speed_cms"], expected["heading_cdeg"],
            expected["hacc_cm"], expected["pdop_c"],
            expected["fix_flags"] & 0x7F, inputs["sats"], 0,
        )
        sealed = seal_block(raw)
        vectors.append({
            "name": case["name"],
            "inputs": inputs,
            "expected": expected,
            "raw_hex": sealed.hex(),
            "crc16_hex": struct.pack("<H", crc16_ccitt_false(sealed[:30])).hex(),
        })
    return vectors


DIAG_INPUTS = [
    {
        "name": "cold_boot_healthy",
        "unix_ms": 1767225600000, "mcu_temp_c": 42, "reset_reason": 1,
        "free_sram_kb": 200, "rb_high_water": 512, "storage_max_write_ms": 12,
        "uart_rx_drops": 0, "storage_write_errors": 0, "uptime_sec": 120,
        "housing_temp_c": 35, "reserved_debug_hex": "000000",
        "record_type": 128, "reserved_flags": 0,
    },
    {
        "name": "hot_boot_brownout",
        "unix_ms": 1767225660000, "mcu_temp_c": 81, "reset_reason": 9,
        "free_sram_kb": 180, "rb_high_water": 600, "storage_max_write_ms": 45,
        "uart_rx_drops": 3, "storage_write_errors": 1, "uptime_sec": 3600,
        "housing_temp_c": -128, "reserved_debug_hex": "000000",
        "record_type": 129, "reserved_flags": 0,
    },
]


def build_diag_vectors() -> list:
    vectors = []
    for case in DIAG_INPUTS:
        raw = struct.pack(
            "<QbBHHHHHIb3sBBH",
            case["unix_ms"], case["mcu_temp_c"], case["reset_reason"],
            case["free_sram_kb"], case["rb_high_water"], case["storage_max_write_ms"],
            case["uart_rx_drops"], case["storage_write_errors"], case["uptime_sec"],
            case["housing_temp_c"], bytes.fromhex(case["reserved_debug_hex"]),
            case["record_type"] | 0x80, case["reserved_flags"], 0,
        )
        sealed = seal_block(raw)
        vectors.append({
            "name": case["name"],
            "unix_ms": case["unix_ms"],
            "mcu_temp_c": case["mcu_temp_c"],
            "reset_reason": case["reset_reason"],
            "free_sram_kb": case["free_sram_kb"],
            "rb_high_water": case["rb_high_water"],
            "storage_max_write_ms": case["storage_max_write_ms"],
            "uart_rx_drops": case["uart_rx_drops"],
            "storage_write_errors": case["storage_write_errors"],
            "uptime_sec": case["uptime_sec"],
            "housing_temp_c": case["housing_temp_c"],
            "reserved_debug_hex": case["reserved_debug_hex"],
            "record_type": case["record_type"] | 0x80,
            "reserved_flags": case["reserved_flags"],
            "raw_hex": sealed.hex(),
            "crc16_hex": struct.pack("<H", crc16_ccitt_false(sealed[:30])).hex(),
        })
    return vectors


def hmac_vector(name: str, path: str, timestamp: str, nonce_hex: str, body: bytes) -> dict:
    content_length = len(body)
    sha256_hex = hashlib.sha256(body).hexdigest()
    canonical = "\n".join([
        "POST", path, DEVICE_ID, timestamp, nonce_hex,
        str(content_length), sha256_hex,
    ])
    signature = hmac.new(HMAC_KEY, canonical.encode("ascii"), hashlib.sha256).hexdigest()
    return {
        "name": name,
        "method": "POST",
        "path": path,
        "device_id": DEVICE_ID,
        "timestamp": timestamp,
        "nonce_hex": nonce_hex,
        "body_hex": body.hex(),
        "content_length": content_length,
        "sha256_hex": sha256_hex,
        "canonical": canonical,
        "key_hex": HMAC_KEY_HEX,
        "hmac_sha256_hex": signature,
    }


def build_hmac_vectors(header_raw: bytes) -> list:
    health_body = (
        '{"device_id":"90:DA:72:4A:E3:10","uptime_sec":3600,"reset_reason":1,'
        '"fsm_state":"HOME_SYNC","free_sram_kb":200,"ring_high_water":512,'
        '"storage_max_write_ms":12,"uart_rx_drops":0,"storage_write_errors":0,'
        '"rssi_dbm":-57,"mcu_temp_c":42,"housing_temp_c":35}'
    ).encode("ascii")
    return [
        hmac_vector(
            "telemetry_upload", "/api/v1/telemetry/upload", "1767225600",
            "a1b2c3d4e5f60718293a4b5c6d7e8f90", header_raw,
        ),
        hmac_vector(
            "health_upload", "/api/v1/devices/health", "1767225600",
            "0f1e2d3c4b5a69788796a5b4c3d2e1f0", health_body,
        ),
    ]


VALSET_KEYS = [
    (0x20110021, 1, 4),        # CFG-NAVSPG-DYNMODEL = AUTOMOT
    (0x30210001, 2, 100),      # CFG-RATE-MEAS = 100 ms (10 Hz)
    (0x30210002, 2, 1),        # CFG-RATE-NAV = 1
    (0x40520001, 4, 115200),   # CFG-UART1-BAUDRATE
    (0x10740001, 1, 1),        # CFG-UART1OUTPROT-UBX enabled
    (0x10740002, 1, 0),        # CFG-UART1OUTPROT-NMEA disabled
    (0x20910007, 1, 1),        # CFG-MSGOUT-UBX_NAV_PVT_UART1
]


def build_valset_vector() -> dict:
    payload = struct.pack("<BBH", 0, 0x03, 0)
    for key, size, value in VALSET_KEYS:
        payload += struct.pack("<I", key) + value.to_bytes(size, "little")
    assert len(payload) == 44
    frame, ck_a, ck_b = ubx_frame(0x06, 0x8A, payload)
    assert len(frame) == 52
    return {
        "name": "cfg_valset_m10",
        "frame_hex": frame.hex(),
        "payload_hex": payload.hex(),
        "ck_a": ck_a,
        "ck_b": ck_b,
        "keys": [{"key": k, "size": s, "value": v} for k, s, v in VALSET_KEYS],
    }


def build_nav_pvt_vector() -> dict:
    payload = bytearray(92)
    struct.pack_into("<I", payload, 0, 1000)      # iTOW
    struct.pack_into("<H", payload, 4, 2026)      # year
    payload[6] = 1                                # month
    payload[7] = 1                                # day
    payload[8] = 0                                # hour
    payload[9] = 0                                # min
    payload[10] = 0                               # sec
    payload[11] = 0x07                            # valid: date+time+fullyResolved
    struct.pack_into("<I", payload, 12, 0)        # tAcc
    struct.pack_into("<i", payload, 16, 0)        # nano
    payload[20] = 3                               # fixType 3D
    payload[21] = 0x21                            # gnssFixOK | headVehValid
    payload[22] = 0                               # flags2
    payload[23] = 12                              # numSV
    struct.pack_into("<i", payload, 24, 212087000)   # lon
    struct.pack_into("<i", payload, 28, 457489000)   # lat
    struct.pack_into("<i", payload, 32, 85000)       # height
    struct.pack_into("<i", payload, 36, 85000)       # hMSL
    struct.pack_into("<I", payload, 40, 1500)        # hAcc
    struct.pack_into("<I", payload, 44, 0)           # vAcc
    struct.pack_into("<i", payload, 48, 0)           # velN
    struct.pack_into("<i", payload, 52, 0)           # velE
    struct.pack_into("<i", payload, 56, 0)           # velD
    struct.pack_into("<i", payload, 60, 12340)       # gSpeed
    struct.pack_into("<i", payload, 64, 9000000)     # headMot
    struct.pack_into("<I", payload, 68, 0)           # sAcc
    struct.pack_into("<I", payload, 72, 0)           # headAcc
    struct.pack_into("<H", payload, 76, 123)         # pDOP
    frame, ck_a, ck_b = ubx_frame(0x01, 0x07, bytes(payload))
    assert len(frame) == 100
    decoded = {
        "itow": 1000, "year": 2026, "month": 1, "day": 1,
        "hour": 0, "minute": 0, "second": 0, "valid": 0x07, "nano": 0,
        "fix_type": 3, "flags": 0x21, "num_sv": 12,
        "lon_e7": 212087000, "lat_e7": 457489000,
        "height_mm": 85000, "hmsl_mm": 85000,
        "h_acc_mm": 1500, "v_acc_mm": 0,
        "vel_n_mms": 0, "vel_e_mms": 0, "vel_d_mms": 0,
        "g_speed_mms": 12340, "head_mot_e5": 9000000,
        "s_acc_mm": 0, "head_acc_e5": 0, "pdop_c": 123,
    }
    return {
        "name": "nav_pvt_timisoara_nominal",
        "frame_hex": frame.hex(),
        "payload_hex": bytes(payload).hex(),
        "ck_a": ck_a,
        "ck_b": ck_b,
        "decoded": decoded,
    }


def write_lf(path: Path, data: bytes) -> None:
    if b"\r" in data:
        raise SystemExit(f"refusing to write CR bytes: {path}")
    path.write_bytes(data)


def main() -> int:
    if not MD_PATH.is_file():
        print(f"ERROR: hand-authored contract missing: {MD_PATH}", file=sys.stderr)
        return 1

    header = build_header_vector()
    doc = {
        "version": 2,
        "crc16_ccitt_false": build_crc_vectors(),
        "file_header_v2": header,
        "telemetry_record_v2": build_telemetry_vectors(),
        "diag_record_v2": build_diag_vectors(),
        "hmac_sha256_vectors": build_hmac_vectors(bytes.fromhex(header["raw_hex"])),
        "ubx_vectors": [build_valset_vector(), build_nav_pvt_vector()],
    }
    json_bytes = (json.dumps(doc, indent=2, sort_keys=False) + "\n").encode("utf-8")
    write_lf(JSON_PATH, json_bytes)

    md_bytes = MD_PATH.read_bytes()
    if b"\r" in md_bytes:
        print(f"ERROR: markdown contains CR bytes: {MD_PATH}", file=sys.stderr)
        return 1

    lines = []
    for rel, data in (
        ("contracts/telemetry_v2_vectors.json", json_bytes),
        ("contracts/api_ingestion_contract.md", md_bytes),
    ):
        digest = hashlib.sha256(data).hexdigest()
        lines.append(f"{digest}  {rel}")
        print(f"{digest}  {rel}")
    write_lf(MANIFEST_PATH, ("\n".join(lines) + "\n").encode("utf-8"))
    return 0


if __name__ == "__main__":
    sys.exit(main())

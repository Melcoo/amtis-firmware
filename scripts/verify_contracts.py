#!/usr/bin/env python3
"""Independent verifier for the frozen AMTIS Phase 1 contracts.

Standard library only. Does NOT import the generator: every CRC, packed
block, clamp, HMAC/SHA-256, and UBX frame is recomputed here from first
principles and compared against contracts/telemetry_v2_vectors.json.
Also checks LF cleanliness, the SHA-256 manifest, and API markdown anchors.
Exit 0 only if every group passes; on failure prints the first mismatch.
"""

import hashlib
import hmac
import json
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
JSON_REL = "contracts/telemetry_v2_vectors.json"
MD_REL = "contracts/api_ingestion_contract.md"
MANIFEST_REL = "contracts/CONTRACT_SHA256.txt"

DEVICE_MAC = bytes([0x90, 0xDA, 0x72, 0x4A, 0xE3, 0x10])
DEVICE_ID = "90:DA:72:4A:E3:10"
FW_GIT_HASH = 0xE578F4D6
NOMINAL_UNIX_MS = 1767225600000
KEY = bytes(range(32))

GROUPS = []


class Mismatch(Exception):
    pass


def check(cond, label):
    if not cond:
        raise Mismatch(label)


def eq(actual, expected, label):
    if actual != expected:
        raise Mismatch(f"{label}: expected {expected!r}, got {actual!r}")


def crc16(data):
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def sealed(raw32, discriminator=None):
    check(len(raw32) == 32, "sealed(): input must be 32 bytes")
    block = bytearray(raw32)
    if discriminator is not None:
        block[28] = discriminator
    crc = crc16(bytes(block[:30]))
    block[30] = crc & 0xFF
    block[31] = (crc >> 8) & 0xFF
    return bytes(block), crc


def clamp_speed(v):
    return 0 if v <= 0 else min(v // 10, 65535)


def clamp_heading(v):
    return (v % 36000000) // 1000


def clamp_hacc(v):
    return min(v // 10, 65535)


def clamp_pdop(v):
    return min(v, 65535)


def fix_flags(gnss, diff, headveh, fix_type):
    return ((1 if gnss else 0) | (2 if diff else 0) | (4 if headveh else 0)
            | ((fix_type << 3) & 0x38)) & 0x3F


def fletcher(data):
    a = b = 0
    for byte in data:
        a = (a + byte) & 0xFF
        b = (b + a) & 0xFF
    return a, b


def hexbytes(text, label, nbytes=None):
    check(re.fullmatch(r"[0-9a-f]*", text) is not None, f"{label}: not lowercase hex")
    check(len(text) % 2 == 0, f"{label}: odd hex length")
    raw = bytes.fromhex(text)
    if nbytes is not None:
        eq(len(raw), nbytes, f"{label}: byte length")
    return raw


def crc_le_ok(raw, crc_hex, label):
    eq(len(raw), 32, f"{label}: raw length")
    eq(len(crc_hex), 4, f"{label}: crc16_hex length")
    stored = raw[30] | (raw[31] << 8)
    eq(stored, crc16(raw[:30]), f"{label}: stored CRC vs recomputed")
    eq(raw[30:31 + 1].hex(), crc_hex, f"{label}: crc16_hex LE bytes at 30/31")


def verify_lf_and_manifest():
    blobs = {}
    for rel in (JSON_REL, MD_REL, MANIFEST_REL):
        data = (ROOT / rel).read_bytes()
        check(b"\r" not in data, f"{rel}: contains CR bytes")
        check(b"\r\n" not in data, f"{rel}: contains CRLF")
        blobs[rel] = data
    lines = blobs[MANIFEST_REL].decode("utf-8").split("\n")
    check(lines[-1] == "", f"{MANIFEST_REL}: missing final LF")
    lines = lines[:-1]
    eq(len(lines), 2, f"{MANIFEST_REL}: line count")
    expected_order = [JSON_REL, MD_REL]
    for line, rel in zip(lines, expected_order):
        m = re.fullmatch(r"([0-9a-f]{64})  (\S+)", line)
        check(m is not None, f"{MANIFEST_REL}: bad line format (need exactly two spaces): {line!r}")
        eq(m.group(2), rel, f"{MANIFEST_REL}: path/order")
        eq(m.group(1), hashlib.sha256(blobs[rel]).hexdigest(), f"{MANIFEST_REL}: digest for {rel}")
    GROUPS.append("lf_cleanliness+manifest")
    return json.loads(blobs[JSON_REL].decode("utf-8")), blobs[MD_REL].decode("utf-8")


def verify_crc(doc):
    vectors = doc["crc16_ccitt_false"]
    eq(len(vectors), 4, "crc16_ccitt_false: count")
    eq([v["name"] for v in vectors],
       ["empty", "check_123456789", "zeros_30", "ff_30"], "crc16_ccitt_false: names/order")
    for v in vectors:
        if "input_ascii" in v:
            data = v["input_ascii"].encode("ascii")
        else:
            data = hexbytes(v["input_hex"], f"crc16[{v['name']}].input_hex")
        expected = 0xFFFF if len(data) == 0 else crc16(data)
        eq(v["expected"], expected, f"crc16[{v['name']}].expected")
    eq(vectors[0]["expected"], 65535, "crc16[empty].expected")
    eq(vectors[1]["expected"], 0x29B1, "crc16[check_123456789].expected")
    GROUPS.append("crc16_ccitt_false")


def verify_header(doc):
    h = doc["file_header_v2"]
    eq(h["name"], "part_header_timisoara", "file_header_v2.name")
    eq(h["magic"], "AMTS", "file_header_v2.magic")
    eq(h["schema_ver"], 2, "file_header_v2.schema_ver")
    eq(h["record_size"], 32, "file_header_v2.record_size")
    eq(h["device_mac_hex"], DEVICE_MAC.hex(), "file_header_v2.device_mac_hex")
    eq(h["boot_count"], 7, "file_header_v2.boot_count")
    eq(h["start_unix_ms"], NOMINAL_UNIX_MS, "file_header_v2.start_unix_ms")
    eq(h["fw_git_hash"], FW_GIT_HASH, "file_header_v2.fw_git_hash (0xE578F4D6)")
    eq(h["boot_temp_c"], 34, "file_header_v2.boot_temp_c")
    eq(h["max_temp_c"], 0, "file_header_v2.max_temp_c")
    raw = struct.pack("<4sBB6sIQIbbH", b"AMTS", 2, 32, DEVICE_MAC, 7,
                      NOMINAL_UNIX_MS, FW_GIT_HASH, 34, 0, 0)
    block, crc = sealed(raw)
    eq(h["raw_hex"], block.hex(), "file_header_v2.raw_hex")
    eq(h["crc16_hex"], struct.pack("<H", crc).hex(), "file_header_v2.crc16_hex")
    crc_le_ok(block, h["crc16_hex"], "file_header_v2")
    GROUPS.append("file_header_v2")


def verify_telemetry(doc):
    vectors = doc["telemetry_record_v2"]
    eq(len(vectors), 4, "telemetry_record_v2: count")
    names = ["timisoara_nominal_3d", "negative_altitude_and_high_heading",
             "saturation_and_heading_wrap_negative", "invalid_no_fix"]
    eq([v["name"] for v in vectors], names, "telemetry_record_v2: names/order")
    for v in vectors:
        label = f"telemetry[{v['name']}]"
        i = v["inputs"]
        e = v["expected"]
        speed = clamp_speed(i["gSpeed_mms"])
        heading = clamp_heading(i["headMot_e5"])
        hacc = clamp_hacc(i["hAcc_mm"])
        pdop = clamp_pdop(i["pDOP_c"])
        flags = fix_flags(i["gnssFixOK"], i["diffSoln"], i["headVehValid"], i["fixType"])
        eq(e["speed_cms"], speed, f"{label}.expected.speed_cms")
        eq(e["heading_cdeg"], heading, f"{label}.expected.heading_cdeg")
        eq(e["hacc_cm"], hacc, f"{label}.expected.hacc_cm")
        eq(e["pdop_c"], pdop, f"{label}.expected.pdop_c")
        eq(e["fix_flags"], flags, f"{label}.expected.fix_flags")
        raw = struct.pack("<QiiiHHHHBBH", i["unix_ms"], i["lat_e7"], i["lon_e7"],
                          i["alt_mm"], speed, heading, hacc, pdop,
                          flags & 0x7F, i["sats"], 0)
        block, crc = sealed(raw, discriminator=raw[28] & 0x7F)
        eq(v["raw_hex"], block.hex(), f"{label}.raw_hex")
        eq(v["crc16_hex"], struct.pack("<H", crc).hex(), f"{label}.crc16_hex")
        crc_le_ok(block, v["crc16_hex"], label)
        eq(block[28] & 0x80, 0, f"{label}: fix_flags bit7 must be clear")
    eq(vectors[0]["expected"]["fix_flags"], 0x1D, "telemetry[nominal].fix_flags == 0x1D")
    GROUPS.append("telemetry_record_v2")


def verify_diag(doc):
    vectors = doc["diag_record_v2"]
    eq(len(vectors), 2, "diag_record_v2: count")
    eq([v["name"] for v in vectors], ["cold_boot_healthy", "hot_boot_brownout"],
       "diag_record_v2: names/order")
    for v in vectors:
        label = f"diag[{v['name']}]"
        raw = struct.pack(
            "<QbBHHHHHIb3sBBH",
            v["unix_ms"], v["mcu_temp_c"], v["reset_reason"], v["free_sram_kb"],
            v["rb_high_water"], v["storage_max_write_ms"], v["uart_rx_drops"],
            v["storage_write_errors"], v["uptime_sec"], v["housing_temp_c"],
            hexbytes(v["reserved_debug_hex"], f"{label}.reserved_debug_hex", 3),
            v["record_type"], v["reserved_flags"], 0)
        block, crc = sealed(raw, discriminator=raw[28] | 0x80)
        eq(v["raw_hex"], block.hex(), f"{label}.raw_hex")
        eq(v["crc16_hex"], struct.pack("<H", crc).hex(), f"{label}.crc16_hex")
        crc_le_ok(block, v["crc16_hex"], label)
        eq(block[28] & 0x80, 0x80, f"{label}: record_type bit7 must be set")
    eq(vectors[0]["record_type"], 0x80, "diag[cold].record_type")
    eq(vectors[1]["record_type"], 0x81, "diag[hot].record_type")
    eq(vectors[1]["housing_temp_c"], -128, "diag[hot].housing_temp_c uncalibrated")
    GROUPS.append("diag_record_v2")


def verify_hmac(doc):
    vectors = doc["hmac_sha256_vectors"]
    eq(len(vectors), 2, "hmac_sha256_vectors: count")
    eq([v["name"] for v in vectors], ["telemetry_upload", "health_upload"],
       "hmac_sha256_vectors: names/order")
    header_raw = hexbytes(doc["file_header_v2"]["raw_hex"], "hmac body source", 32)
    health_body = (
        '{"device_id":"90:DA:72:4A:E3:10","uptime_sec":3600,"reset_reason":1,'
        '"fsm_state":"HOME_SYNC","free_sram_kb":200,"ring_high_water":512,'
        '"storage_max_write_ms":12,"uart_rx_drops":0,"storage_write_errors":0,'
        '"rssi_dbm":-57,"mcu_temp_c":42,"housing_temp_c":35}'
    ).encode("ascii")
    bodies = [header_raw, health_body]
    paths = ["/api/v1/telemetry/upload", "/api/v1/devices/health"]
    nonces = ["a1b2c3d4e5f60718293a4b5c6d7e8f90", "0f1e2d3c4b5a69788796a5b4c3d2e1f0"]
    for v, body, path, nonce in zip(vectors, bodies, paths, nonces):
        label = f"hmac[{v['name']}]"
        eq(v["method"], "POST", f"{label}.method")
        eq(v["path"], path, f"{label}.path")
        eq(v["device_id"], DEVICE_ID, f"{label}.device_id")
        eq(v["timestamp"], "1767225600", f"{label}.timestamp")
        eq(v["nonce_hex"], nonce, f"{label}.nonce_hex")
        eq(len(v["nonce_hex"]), 32, f"{label}.nonce_hex length")
        eq(v["key_hex"], KEY.hex(), f"{label}.key_hex")
        eq(v["body_hex"], body.hex(), f"{label}.body_hex")
        eq(v["content_length"], len(body), f"{label}.content_length")
        sha = hashlib.sha256(body).hexdigest()
        eq(v["sha256_hex"], sha, f"{label}.sha256_hex")
        canonical = "\n".join(["POST", path, DEVICE_ID, "1767225600", nonce,
                               str(len(body)), sha])
        eq(v["canonical"], canonical, f"{label}.canonical")
        check(not canonical.endswith("\n"), f"{label}.canonical trailing newline")
        eq(canonical.count("\n"), 6, f"{label}.canonical line count")
        sig = hmac.new(KEY, canonical.encode("ascii"), hashlib.sha256).hexdigest()
        eq(v["hmac_sha256_hex"], sig, f"{label}.hmac_sha256_hex")
    GROUPS.append("hmac_sha256_vectors")


def verify_valset(doc):
    v = doc["ubx_vectors"][0]
    eq(v["name"], "cfg_valset_m10", "ubx[0].name")
    keys = v["keys"]
    expected_keys = [
        {"key": 0x20110021, "size": 1, "value": 4},
        {"key": 0x30210001, "size": 2, "value": 100},
        {"key": 0x30210002, "size": 2, "value": 1},
        {"key": 0x40520001, "size": 4, "value": 115200},
        {"key": 0x10740001, "size": 1, "value": 1},
        {"key": 0x10740002, "size": 1, "value": 0},
        {"key": 0x20910007, "size": 1, "value": 1},
    ]
    eq(keys, expected_keys, "ubx[valset].keys")
    payload = bytearray(struct.pack("<BBH", 0, 3, 0))
    for k in keys:
        payload += struct.pack("<I", k["key"]) + k["value"].to_bytes(k["size"], "little")
    eq(len(payload), 44, "ubx[valset]: payload length")
    eq(v["payload_hex"], bytes(payload).hex(), "ubx[valset].payload_hex")
    body = bytes([0x06, 0x8A]) + struct.pack("<H", 44) + bytes(payload)
    a, b = fletcher(body)
    frame = bytes([0xB5, 0x62]) + body + bytes([a, b])
    eq(len(frame), 52, "ubx[valset]: frame length")
    eq(v["frame_hex"], frame.hex(), "ubx[valset].frame_hex")
    eq(v["ck_a"], a, "ubx[valset].ck_a")
    eq(v["ck_b"], b, "ubx[valset].ck_b")
    GROUPS.append("ubx_cfg_valset")


def verify_nav_pvt(doc):
    v = doc["ubx_vectors"][1]
    eq(v["name"], "nav_pvt_timisoara_nominal", "ubx[1].name")
    payload = bytearray(92)
    fields = [
        ("<I", 0, 1000), ("<H", 4, 2026), ("<B", 6, 1), ("<B", 7, 1),
        ("<B", 8, 0), ("<B", 9, 0), ("<B", 10, 0), ("<B", 11, 0x07),
        ("<I", 12, 0), ("<i", 16, 0), ("<B", 20, 3), ("<B", 21, 0x21),
        ("<B", 22, 0), ("<B", 23, 12),
        ("<i", 24, 212087000), ("<i", 28, 457489000),
        ("<i", 32, 85000), ("<i", 36, 85000),
        ("<I", 40, 1500), ("<I", 44, 0),
        ("<i", 48, 0), ("<i", 52, 0), ("<i", 56, 0),
        ("<i", 60, 12340), ("<i", 64, 9000000),
        ("<I", 68, 0), ("<I", 72, 0), ("<H", 76, 123),
    ]
    for fmt, off, value in fields:
        struct.pack_into(fmt, payload, off, value)
    eq(v["payload_hex"], bytes(payload).hex(), "ubx[pvt].payload_hex")
    body = bytes([0x01, 0x07]) + struct.pack("<H", 92) + bytes(payload)
    a, b = fletcher(body)
    frame = bytes([0xB5, 0x62]) + body + bytes([a, b])
    eq(len(frame), 100, "ubx[pvt]: frame length")
    eq(v["frame_hex"], frame.hex(), "ubx[pvt].frame_hex")
    eq(v["ck_a"], a, "ubx[pvt].ck_a")
    eq(v["ck_b"], b, "ubx[pvt].ck_b")

    d = v["decoded"]
    decode_map = [
        ("itow", "<I", 0), ("year", "<H", 4), ("month", "<B", 6), ("day", "<B", 7),
        ("hour", "<B", 8), ("minute", "<B", 9), ("second", "<B", 10),
        ("valid", "<B", 11), ("nano", "<i", 16), ("fix_type", "<B", 20),
        ("flags", "<B", 21), ("num_sv", "<B", 23),
        ("lon_e7", "<i", 24), ("lat_e7", "<i", 28),
        ("height_mm", "<i", 32), ("hmsl_mm", "<i", 36),
        ("h_acc_mm", "<I", 40), ("v_acc_mm", "<I", 44),
        ("vel_n_mms", "<i", 48), ("vel_e_mms", "<i", 52), ("vel_d_mms", "<i", 56),
        ("g_speed_mms", "<i", 60), ("head_mot_e5", "<i", 64),
        ("s_acc_mm", "<I", 68), ("head_acc_e5", "<I", 72), ("pdop_c", "<H", 76),
    ]
    eq(sorted(d.keys()), sorted(k for k, _, _ in decode_map), "ubx[pvt].decoded keys")
    for key, fmt, off in decode_map:
        eq(d[key], struct.unpack_from(fmt, payload, off)[0], f"ubx[pvt].decoded.{key}")

    nominal = doc["telemetry_record_v2"][0]["inputs"]
    eq(d["fix_type"], nominal["fixType"], "pvt vs nominal fixType")
    eq(d["flags"] & 0x01, nominal["gnssFixOK"], "pvt vs nominal gnssFixOK")
    eq((d["flags"] >> 1) & 0x01, nominal["diffSoln"], "pvt vs nominal diffSoln")
    eq((d["flags"] >> 5) & 0x01, nominal["headVehValid"], "pvt vs nominal headVehValid")
    eq(d["num_sv"], nominal["sats"], "pvt vs nominal sats")
    eq(d["lon_e7"], nominal["lon_e7"], "pvt vs nominal lon_e7")
    eq(d["lat_e7"], nominal["lat_e7"], "pvt vs nominal lat_e7")
    eq(d["hmsl_mm"], nominal["alt_mm"], "pvt vs nominal alt_mm")
    eq(d["h_acc_mm"], nominal["hAcc_mm"], "pvt vs nominal hAcc_mm")
    eq(d["g_speed_mms"], nominal["gSpeed_mms"], "pvt vs nominal gSpeed_mms")
    eq(d["head_mot_e5"], nominal["headMot_e5"], "pvt vs nominal headMot_e5")
    eq(d["pdop_c"], nominal["pDOP_c"], "pvt vs nominal pDOP_c")
    eq(nominal["unix_ms"], NOMINAL_UNIX_MS, "pvt vs nominal unix_ms")
    eq((d["year"], d["month"], d["day"], d["hour"], d["minute"], d["second"], d["nano"]),
       (2026, 1, 1, 0, 0, 0, 0), "pvt date/time == 2026-01-01T00:00:00Z")
    eq(fix_flags(d["flags"] & 1, (d["flags"] >> 1) & 1, (d["flags"] >> 5) & 1, d["fix_type"]),
       0x1D, "pvt decoded fix_flags == 0x1D")
    GROUPS.append("ubx_nav_pvt")


ANCHORS = [
    "90 DA 72 4A E3 10",
    "90:DA:72:4A:E3:10",
    "^[0-9A-F]{2}(:[0-9A-F]{2}){5}$",
    "/api/v1/telemetry/upload",
    "/api/v1/devices/health",
    "X-Device-ID",
    "X-Timestamp",
    "X-Nonce",
    "X-Content-SHA256",
    "X-HMAC-Signature",
    "X-Ride-Filename",
    "Unix seconds",
    "300 seconds",
    "16 bytes",
    "32 lowercase hex",
    "600 seconds",
    "HMAC-SHA256",
    "32-byte",
    'method + "\\n" + path + "\\n" + device_id + "\\n" + timestamp + "\\n" + nonce_hex + "\\n" + str(content_length) + "\\n" + sha256_hex',
    "NO trailing newline",
    "lowercase hex",
    "uppercase",
    "RID_<boot>_<unixms>.bin",
    "^RID_[0-9]+_[0-9]+\\.bin$",
    "64 chars",
    "52428800",
    "50 MB",
    "16384",
    "10 Hz",
    "1-minute",
    "201",
    "200",
    "400",
    "401",
    "409",
    "413",
    "500",
    "pinned root CA",
    "setInsecure()",
    "ACCEPTED",
    "DUPLICATE",
    "REJECTED",
    "application/octet-stream",
    "application/json",
    "source of truth",
    "parse the 32-byte records by offsets",
]


def verify_anchors(md_text):
    for anchor in ANCHORS:
        check(anchor in md_text, f"api_ingestion_contract.md: missing anchor {anchor!r}")
    formula = ('method + "\\n" + path + "\\n" + device_id + "\\n" + timestamp + "\\n"'
               ' + nonce_hex + "\\n" + str(content_length) + "\\n" + sha256_hex')
    check(f"```text\n{formula}\n```" in md_text,
          "api_ingestion_contract.md: canonical formula must be in a code block")
    GROUPS.append("api_markdown_anchors")


def main():
    try:
        doc, md_text = verify_lf_and_manifest()
        eq(doc["version"], 2, "top-level version")
        eq(list(doc.keys()),
           ["version", "crc16_ccitt_false", "file_header_v2", "telemetry_record_v2",
            "diag_record_v2", "hmac_sha256_vectors", "ubx_vectors"],
           "top-level keys/order")
        verify_crc(doc)
        verify_header(doc)
        verify_telemetry(doc)
        verify_diag(doc)
        verify_hmac(doc)
        eq(len(doc["ubx_vectors"]), 2, "ubx_vectors: count")
        verify_valset(doc)
        verify_nav_pvt(doc)
        verify_anchors(md_text)
    except Mismatch as exc:
        print(f"FAIL: {exc}")
        return 1
    for group in GROUPS:
        print(f"PASS {group}")
    print(f"ALL PASS ({len(GROUPS)} groups): contracts verified against independent recomputation")
    return 0


if __name__ == "__main__":
    sys.exit(main())

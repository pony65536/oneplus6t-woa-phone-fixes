"""Build the missing ADC4 codec path using the existing ADC1/2/3 schema."""
import hashlib
import json
import struct

import build_acsp_mic1 as builder
from acdb_scan import parse_chunks

BASE = builder.AUDIO / "staged-pkg"
SOURCE = BASE / "ACSP-WinRef-I2S-Mic1"
DEST = BASE / "ACSP-WinRef-I2S-Mic1ADC4"
OLD_INF = "qcacsp_mtp850_winref_i2s_mic1.inf"
NEW_INF = "qcacsp_mtp850_winref_i2s_mic1adc4.inf"
NEW_CAT = "qcacsp_mtp850_winref_i2s_mic1adc4.cat"
SOURCE_ID = 0x20102
DEST_ID = 0x20103


def sha(data):
    return hashlib.sha256(data).hexdigest()


def patch_codec(data):
    original = {name: data[pos + 12:pos + 12 + size] for pos, name, size in parse_chunks(data)}
    chunks = dict(original)
    pool = bytearray(chunks[b"DATAPOOL"])

    def payload(offset):
        size = struct.unpack_from("<I", pool, offset)[0]
        return bytes(pool[offset + 4:offset + 4 + size])

    def entries(table):
        count = struct.unpack_from("<I", table)[0]
        assert len(table) == 4 + count * 12
        return list(struct.iter_unpack("<III", table[4:]))

    def append_entry(table_key, prop, value):
        rows = entries(chunks[table_key])
        assert not any(row[0] == DEST_ID for row in rows)
        src_index, = [i for i, row in enumerate(rows) if row[:2] == (SOURCE_ID, prop)]
        offset = len(pool)
        pool.extend(struct.pack("<I", len(value)))
        pool.extend(value)
        rows.insert(src_index + 1, (DEST_ID, prop, offset))
        chunks[table_key] = struct.pack("<I", len(rows)) + b"".join(struct.pack("<III", *row) for row in rows)
        return offset

    rows = entries(chunks[b"CDCLUT0 "])
    one, two, three = (payload(next(row[2] for row in rows if row[:2] == (path, 0x13252))) for path in [0x20100, 0x20101, SOURCE_ID])
    assert len(one) == len(two) == len(three) == 168
    def distinct_words(a, b):
        return {offset for offset in range(0, len(a), 4) if a[offset:offset + 4] != b[offset:offset + 4]}
    assert distinct_words(one, two) == {8, 24, 124}
    assert distinct_words(one, three) == {8, 24}
    adc4 = bytearray(three)
    assert struct.unpack_from("<I", adc4, 8)[0] == SOURCE_ID
    assert struct.unpack_from("<I", adc4, 24)[0] == 0x10002
    assert struct.unpack_from("<IIII", adc4, 120) == (0x100D000D, 1, 0x100D000F, 1800)
    struct.pack_into("<I", adc4, 8, DEST_ID)
    struct.pack_into("<I", adc4, 24, 0x10003)
    struct.pack_into("<I", adc4, 132, 2700)
    assert distinct_words(three, adc4) == {8, 24, 132}
    cdc_offset = append_entry(b"CDCLUT0 ", 0x13252, adc4)

    labels = entries(chunks[b"CPROPLUT"])
    label = payload(next(row[2] for row in labels if row[:2] == (SOURCE_ID, 0x12A09)))
    assert label == "ADC_3".encode("utf-16le")
    label_offset = append_entry(b"CPROPLUT", 0x12A09, "ADC_4".encode("utf-16le"))
    assert bytes(pool[:len(original[b"DATAPOOL"])]) == original[b"DATAPOOL"]
    chunks[b"DATAPOOL"] = bytes(pool)

    body = b"".join(name + struct.pack("<I", len(value)) + value for name, value in chunks.items())
    header = bytearray(data[:32])
    struct.pack_into("<I", header, 0x1C, len(body))
    result = bytes(header) + body
    checked = {name: result[pos + 12:pos + 12 + size] for pos, name, size in parse_chunks(result)}
    assert checked == chunks
    for key in original:
        if key not in (b"CDCLUT0 ", b"CPROPLUT", b"DATAPOOL"):
            assert original[key] == checked[key]
    return result, {
        "input_sha256": sha(data),
        "output_sha256": sha(result),
        "new_codec_id": hex(DEST_ID),
        "new_codec_config_offset": hex(cdc_offset),
        "new_name_offset": hex(label_offset),
        "source_codec_id": hex(SOURCE_ID),
        "new_micbias": 1,
        "new_micbias_mv": 2700,
        "changed_template_dwords": [8, 24, 132],
        "old_datapool_preserved": True,
    }


def main():
    if DEST.exists():
        raise FileExistsError(DEST)
    manifest = json.loads((SOURCE / "manifest.json").read_text())
    for name, details in manifest["files"].items():
        data = (SOURCE / name).read_bytes()
        assert sha(data) == details["sha256"] and len(data) == details["size"]
    assert manifest["patch"]["new_dw1"] == "0x20103"
    codec, info = patch_codec((SOURCE / "Codec_cal.acdb").read_bytes())
    raw = (SOURCE / OLD_INF).read_bytes()
    enc = "utf-16" if raw.startswith(b"\xff\xfe") else "ascii"
    inf = raw.decode(enc)
    assert inf.count("12/25/2026,1.0.10730.0012") == 1
    assert inf.count("qcacsp_mtp850_winref_i2s_mic1.cat") == 1
    inf = inf.replace("12/25/2026,1.0.10730.0012", "12/25/2026,1.0.10730.0017").replace("qcacsp_mtp850_winref_i2s_mic1.cat", NEW_CAT)
    DEST.mkdir()
    for name in builder.FILES:
        (DEST / name).write_bytes(codec if name == "Codec_cal.acdb" else (SOURCE / name).read_bytes())
    (DEST / NEW_INF).write_bytes(inf.encode(enc))
    wdk = builder.ROOT / "maintenance-tools" / "wdk-26100.6584"
    inf2cat = wdk / "microsoft.windows.wdk.arm64/c/bin/10.0.26100.0/x86/Inf2Cat.exe"
    signtool = wdk / "microsoft.windows.sdk.buildtools/bin/10.0.26100.0/x64/signtool.exe"
    builder.run([str(inf2cat), f"/driver:{DEST}", "/os:10_NI_ARM64,10_GE_ARM64", "/uselocaltime"])
    builder.run([str(signtool), "sign", "/fd", "SHA256", "/f", str(builder.CERT), "/p", "testsign", str(DEST / NEW_CAT)])
    file_info = {path.name: {"size": path.stat().st_size, "sha256": sha(path.read_bytes())} for path in sorted(DEST.iterdir())}
    result = {"source_package": SOURCE.name, "driver_version": "12/25/2026,1.0.10730.0017", "status": "offline candidate; routing and capture not yet verified", "patch": info, "files": file_info}
    (DEST / "manifest.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()


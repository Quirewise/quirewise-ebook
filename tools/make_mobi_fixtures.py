#!/usr/bin/env python3
"""Generates the deterministic MOBI/AZW3 fixtures used by quirewise-ebook tests."""

import pathlib
import struct

MOBI_TYPE_BOOK = 2

BASIC_HTML = """<html><head><title>ignored</title><style>p { color: red; }</style></head><body>
<h1>Mobi Title</h1>
<p>First paragraph with <b>bold</b> and <i>italic</i> and <a href="https://quirewise.example/mobi">link</a>.</p>
<ul><li>First item</li><li>Second item</li></ul>
<blockquote>Quoted text.</blockquote>
<pre>code line</pre>
<img recindex="00001" alt="Cover"/>
<h2>Second Chapter</h2>
<p>Second chapter.</p>
</body></html>"""

SIMPLE_HTML = """<html><body><h1>Simple Mobi</h1><p>First paragraph.</p><p>Second paragraph.</p></body></html>"""

AZW3_HTML = """<html><body><h1>AZW3 Title</h1><p>AZW3 paragraph.</p></body></html>"""


def palmdoc_compress(data: bytes) -> bytes:
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        if c == 0x20 and i + 1 < len(data) and 0x40 <= data[i + 1] <= 0x7F:
            out.append(0x80)
            out.append(data[i + 1] ^ 0x80)
            i += 2
            continue
        if c == 0:
            out.append(0)
        elif 1 <= c <= 8:
            out.append(1)
            out.append(c)
        elif c <= 0x7F:
            out.append(c)
        else:
            # UTF-8 continuation/high bytes: emit 0x01 + byte.
            out.append(1)
            out.append(c)
        i += 1
    return bytes(out)


def build_exth(records):
    body = bytearray()
    for record_type, payload in records:
        body += struct.pack(">LL", record_type, len(payload) + 8) + payload
    header = b"EXTH" + struct.pack(">LL", len(body) + 12, len(records))
    return bytes(header + body)


def build_record0(html: bytes, compression: int, version: int,
                  encryption: int = 0, include_exth: bool = True) -> bytes:
    compressed = palmdoc_compress(html) if compression == 2 else html
    text_records = max(1, (len(compressed) + 4095) // 4096)
    record_size = 4096
    exth = b""
    if include_exth:
        exth = build_exth([
            (100, b"Mobi Author"),
            (503, b"Mobi Book"),
            (504, b"Mobi Subject"),
            (524, struct.pack(">L", 1033)),
            (101, b"Quirewise"),
        ])
    name = b"Mobi Book"
    header_length = 232
    full_name_offset = 16 + header_length + len(exth)
    record = bytearray(16 + header_length)
    struct.pack_into(">H", record, 0, compression)
    struct.pack_into(">L", record, 4, len(html))
    struct.pack_into(">H", record, 8, text_records)
    struct.pack_into(">H", record, 10, record_size)
    struct.pack_into(">H", record, 12, encryption)
    record[16:20] = b"MOBI"
    struct.pack_into(">L", record, 20, header_length)
    struct.pack_into(">L", record, 24, MOBI_TYPE_BOOK)
    struct.pack_into(">L", record, 28, 65001)
    struct.pack_into(">L", record, 32, 1)
    struct.pack_into(">L", record, 36, version)
    for offset in (40, 44, 48, 52, 56, 60):
        struct.pack_into(">L", record, offset, 0xFFFFFFFF)
    struct.pack_into(">L", record, 84, full_name_offset)
    struct.pack_into(">L", record, 88, len(name))
    struct.pack_into(">L", record, 128, 0x40 if include_exth else 0)
    record += exth
    record += name
    return bytes(record)


def build_palmdb(record0: bytes, text_records_data: bytes,
                 text_record_count: int, name: bytes = b"MOBI Fixture") -> bytes:
    records = [record0]
    for index in range(text_record_count):
        start = index * 4096
        records.append(text_records_data[start:start + 4096])
    header = bytearray(78)
    header[0:len(name)] = name
    header[60:64] = b"BOOK"
    header[64:68] = b"MOBI"
    struct.pack_into(">L", header, 68, 1)
    struct.pack_into(">H", header, 76, len(records))
    table_size = 8 * len(records)
    offset = 78 + table_size
    table = bytearray()
    payload = bytearray()
    for record in records:
        table += struct.pack(">LL", offset, 0)
        payload += record
        offset += len(record)
    return bytes(header + table + payload)


def build_mobi(html: str, compression: int = 2, version: int = 6,
               encryption: int = 0) -> bytes:
    text = html.encode("utf-8")
    record0 = build_record0(text, compression, version, encryption)
    if compression == 2:
        payload = palmdoc_compress(text)
    else:
        payload = text
    count = max(1, (len(payload) + 4095) // 4096)
    payload = payload + b"\x00" * (count * 4096 - len(payload))
    return build_palmdb(record0, payload, count)


def basic():
    return build_mobi(BASIC_HTML, compression=2)


def simple():
    return build_mobi(SIMPLE_HTML, compression=1)


def azw3():
    return build_mobi(AZW3_HTML, compression=2, version=8)


def drm():
    return build_mobi(BASIC_HTML, compression=2, encryption=1)


def huffcdic():
    text = BASIC_HTML.encode("utf-8")
    record0 = bytearray(build_record0(text, 1, 6, 0))
    struct.pack_into(">H", record0, 0, 17480)
    return build_palmdb(bytes(record0), text + b"\x00" * (4096 - len(text)), 1)


def header_damaged():
    data = bytearray(basic())
    data[0:78] = b"\x00" * 78
    return bytes(data)


def header_damaged_azw3():
    data = bytearray(azw3())
    data[0:78] = b"\x00" * 78
    return bytes(data)


def broken_table():
    data = bytearray(basic())
    data[76:78] = b"\x00\x00"
    return bytes(data)


def not_mobi():
    return b"PK\x03\x04" + bytes(range(256)) * 4


def emit(name, data, out):
    out.write("static const unsigned char %s[] = {\n" % name)
    for index in range(0, len(data), 12):
        chunk = data[index:index + 12]
        out.write("    " + ", ".join("0x%02x" % byte for byte in chunk) + ",\n")
    out.write("};\n")
    out.write("static const size_t %s_size = %d;\n\n" % (name, len(data)))


def main():
    root = pathlib.Path(__file__).resolve().parent.parent
    fixtures = {
        "qw_mobi_fixture_basic": basic(),
        "qw_mobi_fixture_simple": simple(),
        "qw_mobi_fixture_azw3": azw3(),
        "qw_mobi_fixture_drm": drm(),
        "qw_mobi_fixture_huffcdic": huffcdic(),
        "qw_mobi_fixture_header_damaged": header_damaged(),
        "qw_mobi_fixture_header_damaged_azw3": header_damaged_azw3(),
        "qw_mobi_fixture_broken_table": broken_table(),
        "qw_mobi_fixture_not_mobi": not_mobi(),
    }
    fixtures_dir = root / "tests" / "fixtures"
    fixtures_dir.mkdir(exist_ok=True)
    for name, data in fixtures.items():
        suffix = ".azw3" if "azw3" in name else ".mobi"
        (fixtures_dir / (name.replace("qw_mobi_fixture_", "") + suffix)).write_bytes(data)
    target = root / "tests" / "mobi_fixtures.h"
    with open(target, "w", encoding="utf-8", newline="\n") as out:
        out.write("/* Generated by tools/make_mobi_fixtures.py - do not edit. */\n")
        out.write("#ifndef QUIREWISE_MOBI_FIXTURES_H\n#define QUIREWISE_MOBI_FIXTURES_H\n\n")
        out.write("#include <stddef.h>\n\n")
        for name, data in fixtures.items():
            emit(name, data, out)
        out.write("#endif /* QUIREWISE_MOBI_FIXTURES_H */\n")
    print("wrote", target, "entries", len(fixtures))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Generates the deterministic EPUB fixtures used by quirewise-ebook tests."""

import base64
import pathlib
import zipfile
from io import BytesIO

PNG = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk"
    "+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="
)

CONTAINER = """<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
<rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>"""

OPF = """<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:identifier id="uid">urn:uuid:11111111-2222-3333-4444-555555555555</dc:identifier>
<dc:title>Ebook Title</dc:title>
<dc:creator>Ebook Author</dc:creator>
<dc:language>en</dc:language>
<dc:subject>Reading</dc:subject>
<dc:description>An ebook fixture</dc:description>
</metadata>
<manifest>
<item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/>
<item id="ch2" href="ch2.xhtml" media-type="application/xhtml+xml"/>
<item id="img" href="images/pic.png" media-type="image/png"/>
</manifest>
<spine><itemref idref="ch1"/><itemref idref="ch2"/></spine>
</package>"""

CH1 = """<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml">
<head><title>Chapter One</title></head>
<body>
<h1>Chapter One</h1>
<p>Plain text with <strong>bold</strong> and <em>italic</em> and <a href="https://quirewise.example/book">a link</a>.</p>
<ul><li>First item</li><li>Second item<ul><li>Nested item</li></ul></li></ul>
<table><tr><th>Name</th><th>Value</th></tr><tr><td>System</td><td>Quirewise</td></tr></table>
<pre><code class="language-c">int main(void);</code></pre>
<figure><img src="images/pic.png" alt="A blue square"/><figcaption>Figure caption</figcaption></figure>
<blockquote>Quoted text.</blockquote>
</body></html>"""

CH2 = """<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml">
<head><title>Chapter Two</title></head>
<body><h2>Chapter Two</h2><p>Second chapter.</p></body></html>"""

SIMPLE_OPF = """<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:title>Simple Book</dc:title><dc:creator>Simple Author</dc:creator>
</metadata>
<manifest><item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/></manifest>
<spine><itemref idref="ch1"/></spine>
</package>"""

SIMPLE_CH1 = """<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml"><body>
<h1>Simple Book</h1>
<p>First paragraph.</p>
<p>Second paragraph.</p>
</body></html>"""


def build_epub(parts, mimetype=b"application/epub+zip"):
    buffer = BytesIO()
    with zipfile.ZipFile(buffer, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        info = zipfile.ZipInfo("mimetype", date_time=(1980, 1, 1, 0, 0, 0))
        info.compress_type = zipfile.ZIP_STORED
        info.external_attr = 0o600 << 16
        archive.writestr(info, mimetype)
        for name, payload in parts:
            info = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o600 << 16
            archive.writestr(info, payload)
    return buffer.getvalue()


def basic():
    return build_epub([
        ("META-INF/container.xml", CONTAINER),
        ("OEBPS/content.opf", OPF),
        ("OEBPS/ch1.xhtml", CH1),
        ("OEBPS/ch2.xhtml", CH2),
        ("OEBPS/images/pic.png", PNG),
    ])


def simple():
    return build_epub([
        ("META-INF/container.xml", CONTAINER),
        ("OEBPS/content.opf", SIMPLE_OPF),
        ("OEBPS/ch1.xhtml", SIMPLE_CH1),
    ])


def missing_container():
    return build_epub([
        ("OEBPS/content.opf", OPF),
        ("OEBPS/ch1.xhtml", CH1),
    ])


def broken_chapter():
    broken = CH1.replace("</h1>", "</h2>", 1)
    opf = OPF.replace('<item id="ch2" href="ch2.xhtml" media-type="application/xhtml+xml"/>', "")
    opf = opf.replace('<itemref idref="ch2"/>', "")
    return build_epub([
        ("META-INF/container.xml", CONTAINER),
        ("OEBPS/content.opf", opf),
        ("OEBPS/ch1.xhtml", broken),
    ])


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
        "qw_epub_fixture_basic": basic(),
        "qw_epub_fixture_simple": simple(),
        "qw_epub_fixture_missing_container": missing_container(),
        "qw_epub_fixture_broken_chapter": broken_chapter(),
    }
    fixtures_dir = root / "tests" / "fixtures"
    fixtures_dir.mkdir(exist_ok=True)
    for name, data in fixtures.items():
        (fixtures_dir / (name.replace("qw_epub_fixture_", "") + ".epub")).write_bytes(data)
    target = root / "tests" / "epub_fixtures.h"
    with open(target, "w", encoding="utf-8", newline="\n") as out:
        out.write("/* Generated by tools/make_epub_fixtures.py - do not edit. */\n")
        out.write("#ifndef QUIREWISE_EPUB_FIXTURES_H\n#define QUIREWISE_EPUB_FIXTURES_H\n\n")
        out.write("#include <stddef.h>\n\n")
        for name, data in fixtures.items():
            emit(name, data, out)
        out.write("#endif /* QUIREWISE_EPUB_FIXTURES_H */\n")
    print("wrote", target, "entries", len(fixtures))


if __name__ == "__main__":
    main()

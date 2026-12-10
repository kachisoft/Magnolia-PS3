"""Verify the SDK staging and the finalized, versioned delivery package."""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zlib

from package_metadata import ROOT, package_name
from package_payload import verify_payload

parser = argparse.ArgumentParser()
parser.parse_args()
TARGET = "Magnolia-PS3"
BUILD = ROOT / "obj"
PACKAGE = BUILD / (TARGET + ".pkg")
STAGING = BUILD / "pkg"
DELIVERY = ROOT / "outputs" / package_name()
SDK_FINAL = BUILD / (TARGET + ".gnpdrm.pkg")
CONTENT_ID = "UP0001-MGNL00001_00-0000000000000000"


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def verify_cutout(image, width, height, description):
    require(image[:8] == b"\x89PNG\r\n\x1a\n" and image[12:16] == b"IHDR" and
            struct.unpack_from(">IIBBBBB", image, 16) == (width, height, 8, 6, 0, 0, 0),
            f"Expected {width}x{height} RGBA artwork for {description}")
    offset = 8
    image_data = bytearray()
    while offset + 12 <= len(image):
        length, kind = struct.unpack_from(">I4s", image, offset)
        if kind == b"IDAT":
            image_data.extend(image[offset + 8:offset + 8 + length])
        if kind == b"IEND":
            break
        offset += length + 12
    # PNG filters have no left or upper neighbours at the first texel.
    scanlines = zlib.decompress(image_data)
    require(len(scanlines) == height * (1 + width * 4) and scanlines[4] == 0,
            f"Expected a transparent corner in {description}")


verify_payload(STAGING, sdk=True)

with tempfile.TemporaryDirectory() as scratch:
    subprocess.run(["pkg", "--extract", str(PACKAGE)], cwd=scratch, check=True)
    extracted = Path(scratch) / CONTENT_ID
    verify_payload(extracted, sdk=True)
    for relative in ("PARAM.SFO", "ICON0.PNG", "USRDIR/EBOOT.BIN"):
        expected = (STAGING / relative).read_bytes()
        actual = (extracted / relative).read_bytes()
        # The SDK records file sizes rounded up to 64 bytes, so its extractor
        # returns the file followed by up to 63 zero bytes of alignment padding.
        require(actual[:len(expected)] == expected, f"Payload mismatch: {relative}")
        padding = actual[len(expected):]
        require(len(padding) < 64 and not any(padding), f"Invalid padding: {relative}")

    verify_cutout((extracted / "ICON0.PNG").read_bytes(), 320, 176, "the XMB icon")

    sfo = (extracted / "PARAM.SFO").read_bytes()
    magic, _, key_start, data_start, count = struct.unpack_from("<4s4I", sfo)
    require(magic == b"\x00PSF", "Invalid SFO magic")
    values = {}
    for i in range(count):
        key_off, fmt, length, _, data_off = struct.unpack_from("<HHIII", sfo, 20 + 16 * i)
        key_pos = key_start + key_off
        key = sfo[key_pos:sfo.index(0, key_pos)].decode()
        if fmt == 0x204:
            pos = data_start + data_off
            values[key] = sfo[pos:pos + length].rstrip(b"\0").decode()
    app_ver = ET.parse(ROOT / "sfo.xml").findtext("./value[@name='APP_VER']", "").strip()
    require(bool(app_ver), "Expected APP_VER in sfo.xml")
    for key, expected in {"CATEGORY": "AT", "TITLE": "Magnolia",
                          "TITLE_ID": "MGNL00001", "APP_VER": app_ver}.items():
        require(values.get(key) == expected, f"Unexpected {key}: {values.get(key)}")
    require((extracted / "USRDIR/EBOOT.BIN").read_bytes()[:4] == b"SCE\0",
            "Executable is not a SELF")
    for name in ("LICENSE", "NOTICE", "CREDITS.md", "OpenSans-OFL.txt",
                 "FAAD2-2.7-COPYING.txt", "Apache-2.0.txt", "LGPL-2.1.txt",
                 "Monocypher-LICENCE.txt", "MPL-2.0.txt",
                 "curl-7.64.1-COPYING.txt", "MbedTLS-2.28.10-LICENSE.txt"):
        require((extracted / "USRDIR/licenses" / name).is_file(),
                f"Missing licence notice: {name}")
    ca = (extracted / "USRDIR/certs/cacert.pem").read_bytes()
    expected_ca = (ROOT / "assets/certs/cacert.pem").read_bytes()
    require(ca[:len(expected_ca)] == expected_ca and not any(ca[len(expected_ca):]),
            "CA bundle payload mismatch")
    artwork = (extracted / "USRDIR/magnolia-ui.png").read_bytes()
    expected_artwork = (ROOT / "assets/branding/magnolia-ui.png").read_bytes()
    require(artwork[:len(expected_artwork)] == expected_artwork and
            not any(artwork[len(expected_artwork):]), "Magnolia artwork payload mismatch")
    verify_cutout(artwork, 192, 192, "the in-app flower")
    fonts = sorted((ROOT / "subtitle-fonts").glob("JFSub-*"))
    require(len(fonts) == 3, "Expected the three subtitle fonts in subtitle-fonts")
    for font in fonts:
        packed = extracted / "USRDIR/fonts" / font.name
        require(packed.exists(), f"Subtitle font missing from package: {font.name}")
        expected = font.read_bytes()
        actual = packed.read_bytes()
        require(actual[:len(expected)] == expected and not any(actual[len(expected):]),
                f"Subtitle font payload mismatch: {font.name}")

for path, should_be_finalized in ((PACKAGE, False), (DELIVERY, True)):
    data = path.read_bytes()
    require(data[:4] == b"\x7fPKG", f"Invalid package header: {path.name}")
    require(struct.unpack_from(">Q", data, 0x18)[0] == len(data),
            f"Package size mismatch: {path.name}")
    finalized = bool(struct.unpack_from(">I", data, 4)[0] & 0x80000000)
    require(finalized == should_be_finalized, f"Incorrect package type: {path.name}")
    require(data[0x30:0x60].rstrip(b"\0").decode() == CONTENT_ID,
            f"Incorrect content ID: {path.name}")
    if should_be_finalized:
        require(data == SDK_FINAL.read_bytes(), "Delivery differs from the SDK's finalized package")
        print(f"{hashlib.sha256(data).hexdigest()}  {path.relative_to(ROOT)}")
print("PKG payloads match staging; Application TV category, icon alpha, executable and subtitle fonts verified.")

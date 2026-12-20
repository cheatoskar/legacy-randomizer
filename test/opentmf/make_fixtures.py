"""Writes the invented TMX answers the OpenTMF test host serves (test/opentmf/fixtures). Nothing here comes from TMX:
the maps, names, uids and times are made up, the GBX files contain only a header (enough for the randomizer's
reader), the screenshots are generated gradients. Run again to rebuild: python test/opentmf/make_fixtures.py"""
import io
import json
import os
import struct
import sys

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "fixtures")

MAPS = [
    # id, name, author, author time, gold, silver, bronze (ms)
    (910001, "Test Loop", "fixture-a", 31210, 33000, 40000, 52000),
    (910002, "$f00Red $fffRoad", "fixture-b", 42100, 45000, 52000, 66000),
    (910003, "Long Jump", "fixture-a", 25980, 27500, 33000, 45000),
    (910004, "Wallride Test", "fixture-c", 55400, 59000, 70000, 90000),
    (910005, "Plain Speed", "fixture-b", 38800, 41000, 48000, 60000),
    (910006, "Last Test Map", "fixture-c", 47500, 50000, 58000, 75000),
]


def u32(v):
    return struct.pack("<I", v)


def s(text):
    b = text.encode("utf-8")
    return u32(len(b)) + b


def uid_of(i):
    return ("OTMFtest%d" % i).ljust(27, "x")[:27]


def jpeg_of(i, w, h):
    img = Image.new("RGB", (w, h))
    px = img.load()
    for y in range(h):
        for x in range(w):
            px[x, y] = ((x * 255 // w + i * 13) % 256, (y * 255 // h + i * 29) % 256, (128 + i * 17) % 256)
    d = ImageDraw.Draw(img)
    d.rectangle((8, 8, w - 9, 28), fill=(0, 0, 0))
    d.text((12, 12), "fixture map %d" % i, fill=(255, 255, 255))
    buf = io.BytesIO()
    img.save(buf, "JPEG", quality=80)
    return buf.getvalue()


def gbx_of(i, name, author, at, gold, silver, bronze):
    info = b"\x05" + u32(3)
    info += u32(0x40000000) + s(uid_of(i)) + u32(0x40000000) + s("Stadium") + u32(0x40000000) + s(author) + s(name)
    thumb_jpg = jpeg_of(i, 128, 72)
    thumb = u32(1) + u32(len(thumb_jpg)) + b"<Thumbnail.jpg>" + thumb_jpg + b"</Thumbnail.jpg><Comments>" + s("invented test map") + b"</Comments>"
    xml = ('<header type="map" exever="3.3.0" exebuild="2011-02-18_17_45" lightmap="0">'
           '<ident uid="%s" name="%s" author="%s"/><desc envir="Stadium" mood="Day" type="Race" nblaps="0" price="0"/>'
           '<times bronze="%d" silver="%d" gold="%d" authortime="%d" authorscore="0"/></header>'
           % (uid_of(i), name.replace("$", "%24"), author, bronze, silver, gold, at))
    chunks = [(0x03043003, info, False), (0x03043005, s(xml), False), (0x03043007, thumb, True)]
    table = b"".join(u32(cid) + u32(len(data) | (0x80000000 if heavy else 0)) for cid, data, heavy in chunks)
    body = u32(len(chunks)) + table + b"".join(data for _, data, _ in chunks)
    return b"GBX" + b"\x06\x00" + b"BUCR" + u32(0x03043000) + u32(len(body)) + body + u32(0) + u32(0)


def api_of(i, name, author, at, gold, silver, bronze):
    return {
        "More": False,
        "Results": [{
            "TrackId": i, "TrackName": name, "UId": uid_of(i), "Uploader": {"Name": author}, "Difficulty": 1,
            "Environment": 7, "AuthorTime": at, "GoldTarget": gold, "SilverTarget": silver, "BronzeTarget": bronze,
            "Tags": [], "UnlimiterVersion": None, "Mood": 1, "Routes": 0, "PrimaryType": 0, "Car": 7,
        }],
    }


def main():
    for sub in ("api", "gbx", "img"):
        os.makedirs(os.path.join(OUT, sub), exist_ok=True)
    for m in MAPS:
        i = m[0]
        with open(os.path.join(OUT, "api", "%d.json" % i), "w", encoding="utf-8", newline="\n") as f:
            json.dump(api_of(*m), f, indent=1)
        with open(os.path.join(OUT, "gbx", "%d.Challenge.Gbx" % i), "wb") as f:
            f.write(gbx_of(*m))
        with open(os.path.join(OUT, "img", "%d.jpg" % i), "wb") as f:
            f.write(jpeg_of(i, 400, 225))
    with open(os.path.join(OUT, "random.txt"), "w", newline="\n") as f:
        f.write("\n".join(str(m[0]) for m in MAPS) + "\n")
    # meta for the test host: id|uid|name (without codes)|author|at|gold|silver|bronze
    with open(os.path.join(OUT, "meta.txt"), "w", encoding="utf-8", newline="\n") as f:
        for m in MAPS:
            i, name, author, at, g, sv, b = m
            plain = name.replace("$f00", "").replace("$fff", "")
            f.write("|".join([str(i), uid_of(i), plain, author, str(at), str(g), str(sv), str(b)]) + "\n")
    print("fixtures written to", OUT)


if __name__ == "__main__":
    sys.exit(main())

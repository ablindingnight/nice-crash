"""Read-only check of disposable PC saves. No game or user profile lookup.

    python -I tools/tests/save_check.py build/tests/t/start build/tests/t/after64 build/tests/t/after32

Supply one or more save directories under build/tests. The first save is
validated too. Each later save is compared with the preceding one. Exits
0 on identical valid saves, 1 for any changed bytes, 2 for invalid input.
Only aggregate counts and byte offsets are printed.
"""
import argparse
from pathlib import Path
import struct

ROOT = (Path(__file__).resolve().parents[2] / "build/tests").resolve()
# mcsys.cpp registers the following tag, version and size combinations.
CHUNKS = (
    ("OPTs", 6, 28008), ("Idnt", 2, 9788), ("Stat", 7, 255952),
    ("ACHV", 3, 8320), ("PCRR", 1, 32), ("Tmus", 0, 25600), ("Rep0", 0, 12),
)
HEADER, PAYLOAD = 0x2040, 0x20D0
FILE_SIZE = 344064
WORD = struct.Struct("<I")
MUSIC = struct.Struct("<i32s64s")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def word(data, offset):
    return WORD.unpack_from(data, offset)[0]


def checksum(data):
    """Game CRC, MSB first. The initial four bytes form a big-endian word."""
    table = []
    for byte in range(256):
        value = byte << 24
        for _ in range(8):
            value = ((value << 1) ^ (0x04C11DB7 if value >> 31 else 0)) & 0xFFFFFFFF
        table.append(value)
    crc = int.from_bytes(data[:4], "big") ^ 0xFFFFFFFF
    for byte in data[4:]:
        crc = (((crc << 8) | byte) & 0xFFFFFFFF) ^ table[crc >> 24]
    return crc ^ 0xFFFFFFFF


def check_stats(data):
    # Mirror stats.cpp FixupNames, including the shared high-score lists.
    names, players, colours = [], [], set()
    values = 0
    identities = range(0, 0x36B10, 0x6E04 + 240 * 116)
    for base in identities:
        count = word(data, base + 0x6E00)
        require(count <= 640, "too many Stat entries")
        for index in range(count):
            pos = base + index * 44
            names.append(word(data, pos + 4))
            values += sum(bool(data[pos + 16 + slot * 12]) for slot in range(3))

    for base in [i + 0x6E04 for i in identities] + [0x36B10]:
        for index in range(240):
            pos = base + index * 116
            if data[pos + 112]:  # HighScoreList::used
                names.append(word(data, pos))
                count = word(data, pos + 108)
                require(count <= 5, "too many scores per list")
                for entry in range(count):
                    score = pos + 8 + 20 * entry
                    players.append(word(data, score))
                    colours.add(data[score + 17])  # PackChoice bits 8..15

    pool = data[0x3D7D0:]
    for offset in names + players:
        # The first string at offset zero is valid.
        require(offset < len(pool) and pool.find(b"\0", offset) >= 0, "bad Stat string offset")
        require(offset == 0 or not pool[offset - 1], "Stat offset inside a string")
    require(all(pool[p] for p in players), "empty score name")
    return (f"{values} set values, {len(players)} named scores, {len(colours)} score colours, "
            f"{len(names) + len(players)} string offsets ({names.count(0) + players.count(0)} zero)")


def read_file(folder, name, size):
    path = (folder / name).resolve()
    require(ROOT in path.parents and path.parent == folder, "use disposable folders under build/tests")
    require(path.stat().st_size == size, f"unexpected {name} length")
    return path.read_bytes()


def read_save(folder):
    folder = folder.resolve()
    data = read_file(folder, "foo.bar", FILE_SIZE)
    magic, version, head, length, crc, count = struct.unpack_from("<4s5I", data, HEADER)
    require((magic, version, head, length, count) == (b"HSCM", 4, PAYLOAD, FILE_SIZE - PAYLOAD, 7),
            "wrong save header")
    require(checksum(data[PAYLOAD:]) == crc, "checksum mismatch")
    blocks = {"banner": data[:HEADER], "header": data[HEADER:PAYLOAD]}
    pos = PAYLOAD
    for i, (tag, version, size) in enumerate(CHUNKS):
        entry = struct.unpack_from("<4sII", data, HEADER + 24 + 12 * i)
        require(entry == (tag[::-1].encode("ascii"), version, size), f"wrong {tag} descriptor")
        blocks[tag] = data[pos:pos + size]
        pos += size
    blocks["padding"] = data[pos:]
    require(blocks["padding"] == bytes(7952), "nonzero save padding")
    blocks["banner.bin"] = read_file(folder, "banner.bin", 61600)

    profiles = blocks["Idnt"]
    slots = [profiles[8 + 24*i:26 + 24*i] for i in range(4)]
    require(all(b"\0" in name for name in slots), "unterminated profile name")
    tracks = list(MUSIC.iter_unpack(blocks["Tmus"]))
    require(len(tracks) == 256 and all(b"\0" in c and b"\0" in s for _, c, s in tracks),
            "invalid 100-byte music record")
    stats = check_stats(blocks["Stat"])
    print(f"  CRC and seven chunks OK, {sum(bool(n[0]) for n in slots)} named profiles, {stats}")
    return blocks


def compare(before, after):
    total = 0
    for tag, previous in before.items():
        current = after[tag]
        offsets = [i for i, (a, b) in enumerate(zip(previous, current, strict=True)) if a != b]
        total += len(offsets)
        if offsets:
            sample = ", ".join(hex(n) for n in offsets[:12])
            print(f"  {tag} changed {len(offsets)} byte{'s' if len(offsets) != 1 else ''}, first offsets {sample}")
            if tag == "Idnt":
                # IdentInfo occupies 188 bytes. Each following VehicleColor occupies 12.
                paints = {(n - 188) // 12 for n in offsets if n >= 188}
                print(f"  {len(paints)} changed driver colour records")
    print(f"  {total} byte{'s' if total != 1 else ''} changed across both files")
    return total


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    args = parser.parse_args()
    previous, changed = None, False
    for index, folder in enumerate(args.folders, 1):
        print(f"Save {index}")
        try:
            current = read_save(folder)
        except OSError:
            parser.error(f"cannot read both files for save {index}")
        except (ValueError, struct.error) as error:
            parser.error(f"save {index}: {error}")
        if previous is not None and compare(previous, current):
            changed = True
        previous = current
    return int(changed)


if __name__ == "__main__":
    raise SystemExit(main())

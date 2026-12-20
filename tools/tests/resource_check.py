"""Read-only layout check for an imported PC game's local disc files.

    python -I tools/tests/resource_check.py PATH_TO_DISC_FILES --type CANV --type STMP
    python -I tools/tests/resource_check.py --config build/tests/d5/scene/userdata/NiceCrash

Only reads set headers and resource tables. Counts each resource once, using
the embedded table or the library entry selected by the game. Reports the
first offset, room after any embedded table, and minimum gap between bodies.
Exits 1 for insufficient space, 2 for inconsistent or unreadable input.
"""
import argparse
from collections import Counter, defaultdict
import csv
from pathlib import Path
import struct


SET = struct.Struct("<13I")             # ResSetHeader
TOC = struct.Struct("<5I")              # ResTocHeader
ENTRY = struct.Struct("<32s4sIiI20x")   # ResEntry through offset
EXTENSIONS = (".res", ".car", ".trk", ".sng")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_at(path, offset, size):
    require(0 <= offset <= path.stat().st_size - size and size >= 0, "invalid table range")
    with path.open("rb") as stream:
        stream.seek(offset)
        data = stream.read(size)
    require(len(data) == size, "incomplete table")
    return data


def header(path):
    h = SET.unpack(read_at(path, 0, SET.size))
    require(h[:3] == (0x52535430, SET.size, 8), "unsupported RST0 header")
    require(h[4] == path.stat().st_size and h[6] + h[9] <= h[4], "unexpected set length")
    return h


def embedded(path, h):
    require(h[8] * ENTRY.size <= h[9], "embedded table exceeds load size")
    return list(ENTRY.iter_unpack(read_at(path, h[6], h[8] * ENTRY.size)))


def library_tables(path):
    h = header(path)
    require(not h[3] & 1, "expected an embedded library table")
    tables = {}
    for name, kind, _, size, offset in embedded(path, h):
        require(kind == b"COTE", "expected an ETOC resource")
        key = name.split(b"\0", 1)[0].decode("ascii").lower()
        require(key not in tables, "duplicate table name")
        tables[key] = read_at(path, h[6] + offset, size)
    return tables


def entries(path, h, tables):
    if not h[3] & 1:
        return embedded(path, h), h[8] * ENTRY.size
    key = path.stem.lower() + ".toc"
    require(key in tables, "missing library table")
    data = tables[key]
    require(TOC.unpack_from(data) == (0, TOC.size, h[5], h[8], h[9]), "table and set disagree")
    end = TOC.size + h[8] * ENTRY.size
    require(end <= len(data), "short library table")
    return list(ENTRY.iter_unpack(data[TOC.size:end])), 0


def measure(sets, required):
    first, clear, gaps = [], [], []
    count = 0
    for layout, prefix in sets:
        if layout:
            first.append(layout[0][0])
            clear.append(layout[0][0] - prefix)
            gaps.extend(b - a - size for (a, size), (b, _) in zip(layout, layout[1:]))
            count += len(layout)
    short = sum(space < required for space in clear + gaps)
    print(f"{len(sets)} sets, {count} entries, first {min(first, default='-')}, "
          f"clear {min(clear, default='-')}, gap {min(gaps, default='-')}, "
          f"{short} below {required} bytes")
    return short


def scan(folder, required, types, index=None):
    files = {p.name.lower(): p for p in folder.iterdir() if p.suffix.lower() in EXTENSIONS}
    require("tocres.res" in files, "no resource library")
    if index is not None:
        with index.open(encoding="utf-8-sig") as f:
            rows = list(csv.DictReader(f, delimiter="\t"))
        require(all(r["status"] == "ok" for r in rows), "incomplete importer index")
        require({r["set"].lower() for r in rows} == set(files) and len(rows) == len(files),
                "set list differs from importer index")
        expected = {r["set"].lower(): int(r["resources"]) for r in rows}

    tables = library_tables(files["tocres.res"])
    loose = {p.name.lower(): p for p in folder.iterdir() if p.suffix.lower() == ".toc"}
    # The loose copies have a 20-byte RES0 wrapper before the table.
    for key, path in loose.items():
        require(key in tables and path.stat().st_size == 20 + len(tables[key]) and
                read_at(path, 20, len(tables[key])) == tables[key], "loose table differs from library")
    print(f"{len(tables)} library tables, {len(loose)} loose copies verified")

    counts = Counter()
    groups = defaultdict(list)
    for key, path in files.items():
        h = header(path)
        records, prefix = entries(path, h, tables)
        if index is not None:
            require(len(records) == expected[key], "entry count differs from importer index")
        counts.update(kind[::-1] for _, kind, _, _, _ in records)
        layout = sorted((off, size) for _, _, _, size, off in records)
        require(all(size >= 0 and h[6] + off + size <= h[4] for off, size in layout),
                "resource outside set")
        resident = [(off, size) for off, size in layout if off + size <= h[9]]
        groups[path.suffix.lower()].append((layout, prefix))
        groups["all"].append((layout, prefix))
        groups["resident"].append((resident, prefix))

    for kind in types:
        print(f"{kind} count {counts[kind.encode('ascii')]}")
    failures = 0
    for label, sets in sorted(groups.items()):
        print(label, end="  ")
        failures += measure(sets, required)
    return int(bool(failures))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", nargs="?", type=Path)
    parser.add_argument("--config", type=Path, help="test folder with dump.ini and sets.tsv")
    parser.add_argument("--header-size", type=int, default=8, help="offsetof(ResData, body)")
    parser.add_argument("--type", action="append", dest="types", help="four ASCII characters")
    args = parser.parse_args()
    if bool(args.folder) == bool(args.config):
        parser.error("pass a disc files directory or --config")
    types = args.types or ["CANV", "STMP"]
    if any(len(k) != 4 or not k.isascii() or not k.isprintable() for k in types):
        parser.error("each type must have four printable ASCII characters")
    if args.header_size <= 0:
        parser.error("header size must be positive")
    try:
        folder, index = args.folder, None
        if args.config:
            text = (args.config / "dump.ini").read_text(encoding="utf-8-sig")
            paths = [line[5:] for line in text.splitlines() if line.startswith("disc=")]
            require(len(paths) == 1 and Path(paths[0]).is_absolute(), "expected a disc directory")
            folder, index = Path(paths[0]), args.config / "sets.tsv"
        return scan(folder, args.header_size, types, index)
    except (OSError, KeyError, UnicodeError, struct.error, csv.Error):
        parser.error("could not read the complete resource tables or importer index")
    except ValueError as error:
        parser.error(str(error))


if __name__ == "__main__":
    raise SystemExit(main())

"""Verify an x64 star award for each car, including every subsequent Rate sample.

For a test build only, copy X64_91_star_trace.patch beside the other patches
in a disposable --x64-patches directory for tools/x64check.py. Run a race.
Check its pictures and exit status separately, then run

    python -I tools/tests/star_check.py path/to/err.txt

Use --require-high to demand coverage of a sequence above 4 GiB. Host
allocation policy alone does not guarantee a high game allocation.
"""
import argparse
from pathlib import Path
import re


EVENT = re.compile(r"\[award\] (send|receive|rate) car=(\d+) seq=((?:0[xX])?[0-9a-fA-F]+)(.*)")


def check(lines, require_high=False):
    # For each car, finish the previous award before accepting another send.
    pending = {}
    sends = high = samples = 0
    for number, line in enumerate(lines, 1):
        if not line.startswith(("[award] send", "[award] receive", "[award] rate")):
            continue
        event = EVENT.fullmatch(line.rstrip())
        if not event:
            raise ValueError(f"line {number}: malformed award event")
        kind, car, address, fields = event.groups()
        where = f"line {number}, car {car}"
        pointer = int(address, 16)
        if not 0 < pointer < 1 << 64:
            raise ValueError(f"{where}: invalid sequence pointer")
        expected, stage = pending.get(car, (None, None))
        if kind == "send":
            if stage in ("send", "receive"):
                raise ValueError(f"{where}: incomplete previous award after {stage}")
            if not re.fullmatch(r" bytes=8(?: float=4)?", fields):
                raise ValueError(f"{where}: expected an eight-byte pointer")
            sends += 1
            high += pointer >= 1 << 32
        else:
            if pointer != expected:
                raise ValueError(f"{where}: {kind} does not match the sender")
            if kind == "receive":
                if stage != "send" or fields:
                    raise ValueError(f"{where}: unexpected Award event")
            else:
                if stage not in ("receive", "rate") or not re.fullmatch(r" alive=[01]", fields):
                    raise ValueError(f"{where}: unexpected Rate event")
                samples += 1
        pending[car] = pointer, kind
    if not sends:
        raise ValueError("no star award observed")
    for car, (_, stage) in pending.items():
        if stage != "rate":
            raise ValueError(f"car {car}: incomplete award after {stage}")
    if require_high and not high:
        raise ValueError("no sequence above 4 GiB observed")
    return sends, high, samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--require-high", action="store_true")
    args = parser.parse_args()
    try:
        with args.log.open(encoding="utf-8", errors="replace") as lines:
            sends, high, samples = check(lines, args.require_high)
    except (OSError, ValueError) as error:
        parser.exit(1, f"FAIL {error}\n")
    print(f"PASS {sends} awards, {high} above 4 GiB, {samples} matching Rate samples")


if __name__ == "__main__":
    main()

"""Serialize hidden Windows game tests across checkouts on the same desktop.

    python -I tools/tests/game_slot.py --timeout 900 -- python -I build/tests/race.py

Or use "with game_slot(timeout=900):" around one game launch through child
exit. Use only one of these approaches. Wrapping an already gated runner
would make it wait on itself. Keep the slot until the game exits, even when
the launcher returns earlier. For long tests check game_pids() - {game.pid}
in the runner's watchdog and yield to a player by ending only your own test.
The helper never changes process priority or terminates other programs.
"""
import argparse
from contextlib import contextmanager
import csv
import ctypes
from ctypes import wintypes
import math
import os
import subprocess
import sys
import time


SLOT = r"Local\NiceCrash.PortTests.GameSlot.v1"


def game_pids():
    """Include renamed test games and launchers. Never treat query failure as idle."""
    listing = subprocess.check_output(
        ["tasklist.exe", "/fo", "csv", "/nh"], text=True, errors="replace",
        creationflags=subprocess.CREATE_NO_WINDOW, timeout=10)
    rows = list(csv.reader(listing.splitlines()))
    if not any(len(row) >= 2 and row[1].isdigit() for row in rows):
        raise RuntimeError("No process list available")
    return {int(row[1]) for row in rows if len(row) >= 2
            and row[0].lower().startswith("nicecrash") and row[0].lower().endswith(".exe")}


@contextmanager
def _reserve(name, timeout, busy, interval):
    if os.name != "nt":
        raise OSError("The game slot requires Windows")
    if not math.isfinite(timeout) or timeout < 0:
        raise ValueError("Expected a finite timeout in seconds")
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateMutexW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR]
    k.CreateMutexW.restype = wintypes.HANDLE
    k.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    k.WaitForSingleObject.restype = wintypes.DWORD
    for fn in (k.ReleaseMutex, k.CloseHandle):
        fn.argtypes = [wintypes.HANDLE]
        fn.restype = wintypes.BOOL
    handle = k.CreateMutexW(None, False, name)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    owned = False
    deadline = time.monotonic() + timeout
    try:
        while not owned:
            ms = max(0, min(500, math.ceil((deadline - time.monotonic()) * 1000)))
            result = k.WaitForSingleObject(handle, ms)
            if result in (0, 0x80):  # WAIT_OBJECT_0 or WAIT_ABANDONED
                owned = True
            elif result != 0x102:  # WAIT_TIMEOUT
                raise ctypes.WinError(ctypes.get_last_error())
            elif time.monotonic() >= deadline:
                raise TimeoutError("Another test runner holds the game slot")
        # A crashed runner may have left its child alive. Players and older
        # scripts can also start the game without taking the mutex.
        while busy():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("A game or launcher is still running")
            time.sleep(min(interval, remaining))
        yield
    finally:
        try:
            if owned and not k.ReleaseMutex(handle):
                raise ctypes.WinError(ctypes.get_last_error())
        finally:
            k.CloseHandle(handle)


def game_slot(timeout=3600):
    """Wait for a free test slot and an idle game process list on this desktop."""
    return _reserve(SLOT, timeout, game_pids, 2.0)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--timeout", type=float, default=3600, help="seconds to wait for the slot")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command
    if command[:1] == ["--"]:
        command = command[1:]
    if not command:
        parser.error("supply -- followed by a foreground test command")
    try:
        with game_slot(args.timeout):
            return subprocess.call(command)
    except TimeoutError as exc:
        print(exc, file=sys.stderr)
        return 124


if __name__ == "__main__":
    sys.exit(main())

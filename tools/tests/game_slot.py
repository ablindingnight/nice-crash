"""Serialize hidden Windows game tests across checkouts on the same desktop, first come, first served.

    python -I tools/tests/game_slot.py --timeout 900 -- python -I build/tests/race.py
    python -I tools/tests/game_slot.py --list      (who is waiting, oldest first)

Or use "with game_slot(timeout=900):" around one game launch through child
exit. Use only one of these approaches. Wrapping an already gated runner
would make it wait on itself. Keep the slot until the game exits, even when
the launcher returns earlier. For long tests check game_pids() - {game.pid}
in the runner's watchdog and yield to a player by ending only your own test.
The helper never changes process priority or terminates other programs.

The order: each waiter keeps a ticket file open in a queue folder in %TEMP% (one per slot name). Only the waiter
with the oldest live ticket asks for the slot's mutex, so runners get the slot in the order they asked. A ticket
whose runner has gone (crashed or killed) is no longer held open and is removed by the next waiter. The mutex is
the same as before, so a runner with an older copy of this file is still kept out (it just does not queue).
A process list that comes back late or empty counts as busy and is asked again, until the timeout.
"""
import argparse
from contextlib import contextmanager
import csv
import ctypes
from ctypes import wintypes
import datetime
import math
import os
import re
import subprocess
import sys
import tempfile
import time
import uuid


SLOT = r"Local\NiceCrash.PortTests.GameSlot.v1"
LIST_TIMEOUT = 30  # seconds for one tasklist call; a loaded PC can take more than 10


def game_pids():
    """Include renamed test games and launchers. Never treat query failure as idle."""
    listing = subprocess.check_output(
        ["tasklist.exe", "/fo", "csv", "/nh"], text=True, errors="replace",
        creationflags=subprocess.CREATE_NO_WINDOW, timeout=LIST_TIMEOUT)
    rows = list(csv.reader(listing.splitlines()))
    if not any(len(row) >= 2 and row[1].isdigit() for row in rows):
        raise RuntimeError("No process list available")
    return {int(row[1]) for row in rows if len(row) >= 2
            and row[0].lower().startswith("nicecrash") and row[0].lower().endswith(".exe")}


def queue_dir(name):
    """The queue folder of one slot name, in %TEMP%."""
    return os.path.join(tempfile.gettempdir(), re.sub(r"[^A-Za-z0-9._-]", "_", name) + ".queue")


class _Ticket:
    """This waiter's place in the queue: a file kept open (so no one else can delete it) until the slot is ours."""

    def __init__(self, folder):
        os.makedirs(folder, exist_ok=True)
        self.folder = folder
        self.name = "%020d-%08d-%s.ticket" % (time.time_ns(), os.getpid(), uuid.uuid4().hex[:8])
        self.path = os.path.join(folder, self.name)
        self.file = open(self.path, "x", encoding="utf-8")
        self.file.write("pid %d, since %s: %s\n" % (os.getpid(), datetime.datetime.now().strftime("%H:%M:%S"),
                                                     " ".join(sys.argv)[:300]))
        self.file.flush()

    def ahead(self):
        """How many live waiters asked before this one. Removes the tickets of waiters that have gone."""
        n = 0
        for t in sorted(os.listdir(self.folder)):
            if not t.endswith(".ticket") or t >= self.name:
                continue
            try:
                os.remove(os.path.join(self.folder, t))  # works only when no process holds it open
            except FileNotFoundError:
                pass
            except OSError:  # held open: its waiter is alive
                n += 1
        return n

    def close(self):
        self.file.close()
        try:
            os.remove(self.path)
        except OSError:
            pass


def _busy(busy):
    """busy(), with a late or empty process list counted as busy (asked again next time), never as idle."""
    try:
        return busy()
    except (subprocess.TimeoutExpired, RuntimeError, OSError):
        return True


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
    ticket = None
    deadline = time.monotonic() + timeout
    try:
        ticket = _Ticket(queue_dir(name))
        while not owned:
            ahead = ticket.ahead()
            if ahead:  # not our turn yet: only the oldest waiter asks for the mutex
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("Another test runner holds the game slot (%d waiting before this one)" % ahead)
                time.sleep(min(0.5, remaining))
                continue
            ms = max(0, min(500, math.ceil((deadline - time.monotonic()) * 1000)))
            result = k.WaitForSingleObject(handle, ms)
            if result in (0, 0x80):  # WAIT_OBJECT_0 or WAIT_ABANDONED
                owned = True
            elif result != 0x102:  # WAIT_TIMEOUT
                raise ctypes.WinError(ctypes.get_last_error())
            elif time.monotonic() >= deadline:
                raise TimeoutError("Another test runner holds the game slot")
        ticket.close()  # the next waiter now queues for the mutex
        ticket = None
        # A crashed runner may have left its child alive. Players and older
        # scripts can also start the game without taking the mutex.
        while _busy(busy):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("A game or launcher is still running")
            time.sleep(min(interval, remaining))
        yield
    finally:
        try:
            if ticket is not None:
                ticket.close()
        finally:
            try:
                if owned and not k.ReleaseMutex(handle):
                    raise ctypes.WinError(ctypes.get_last_error())
            finally:
                k.CloseHandle(handle)


def game_slot(timeout=3600):
    """Wait for a free test slot (in turn) and an idle game process list on this desktop."""
    return _reserve(SLOT, timeout, game_pids, 2.0)


def waiting(name=SLOT):
    """The live tickets of one slot, oldest first: (ticket file name, its first line)."""
    folder = queue_dir(name)
    out = []
    for t in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        if not t.endswith(".ticket"):
            continue
        p = os.path.join(folder, t)
        try:
            os.remove(p)  # a gone waiter's ticket
            continue
        except FileNotFoundError:
            continue
        except OSError:
            pass
        try:
            with open(p, encoding="utf-8", errors="replace") as f:
                out.append((t, f.readline().strip()))
        except OSError:
            out.append((t, "(unreadable)"))
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--timeout", type=float, default=3600, help="seconds to wait for the slot")
    parser.add_argument("--list", action="store_true", help="print the runners waiting for the slot, oldest first")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.list:
        for _, line in waiting():
            print(line)
        return 0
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

"""Offline tests for game_slot.py. Uses private mutex names and no game."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
from threading import Timer
import time
import unittest
from unittest.mock import patch
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
import game_slot


def holder(name, action):
    with game_slot._reserve(name, 5, lambda: False, 0.01):
        print("held", flush=True)
        sys.stdin.readline()
        if action == "abandon":
            os._exit(9)


def waiter(name, label, log):
    """Take the slot in turn and write down that we had it."""
    with game_slot._reserve(name, 20, lambda: False, 0.01):
        with open(log, "a") as f:
            f.write(label + "\n")
        time.sleep(0.1)


def ticket_holder(folder):
    """An older waiter that is still alive: its ticket stays open until stdin closes."""
    t = game_slot._Ticket(folder)
    print("held", flush=True)
    sys.stdin.readline()
    t.close()


@unittest.skipUnless(os.name == "nt", "Windows mutex")
class SlotTests(unittest.TestCase):
    def setUp(self):
        self.name = game_slot.SLOT + "." + uuid.uuid4().hex
        self.queue = game_slot.queue_dir(self.name)
        self.addCleanup(shutil.rmtree, self.queue, True)

    def tickets(self):
        return sorted(t for t in os.listdir(self.queue) if t.endswith(".ticket")) if os.path.isdir(self.queue) else []

    def wait_tickets(self, n):
        end = time.monotonic() + 10
        while len(self.tickets()) < n:
            self.assertLess(time.monotonic(), end, "no ticket appeared")
            time.sleep(0.02)

    def reserve(self, timeout=1, busy=lambda: False):
        return game_slot._reserve(self.name, timeout, busy, 0.01)

    def check_owner(self, action):
        # Keep a reference alive in the waiting process even if the owner dies.
        with subprocess.Popen([sys.executable, "-I", __file__, self.name, action],
                              text=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
            try:
                self.assertEqual(child.stdout.readline().strip(), "held")
                with self.assertRaises(TimeoutError):
                    with self.reserve(0.05):
                        self.fail("both processes entered")
                def finish():
                    child.stdin.write("\n")
                    child.stdin.flush()

                release = Timer(0.2, finish)
                release.start()
                try:
                    with self.reserve(5):
                        self.assertEqual(child.wait(timeout=3), 9 if action == "abandon" else 0)
                finally:
                    release.join()
            finally:
                if child.poll() is None:
                    child.kill()

    def test_serial(self):
        self.check_owner("release")

    def test_abandoned(self):
        self.check_owner("abandon")

    def test_existing_game(self):
        answers = iter([{214}, {214}, set()])
        with self.reserve(busy=lambda: next(answers)):
            self.assertIsNone(next(answers, None))
        with self.assertRaises(TimeoutError):
            with self.reserve(0, lambda: {214}):
                self.fail("ignored a player")

    def test_process_list(self):
        listing = '"NiceCrashGame.exe","24"\n"NiceCrashTest.exe","27"\n"mygame.exe","31"\n'
        with patch.object(subprocess, "check_output", return_value=listing):
            self.assertEqual(game_slot.game_pids(), {24, 27})
        with patch.object(subprocess, "check_output", return_value=""):
            with self.assertRaises(RuntimeError):
                game_slot.game_pids()

    def test_first_come_first_served(self):
        log = os.path.join(self.queue + ".log")
        self.addCleanup(lambda: os.path.exists(log) and os.remove(log))
        children = []
        with self.reserve(5):
            self.assertEqual(self.tickets(), [])  # the holder's own ticket is gone once it has the slot
            for i, label in enumerate("ABCD"):
                children.append(subprocess.Popen([sys.executable, "-I", __file__, self.name, "waiter", label, log]))
                self.wait_tickets(i + 1)  # each one queued before the next starts
        for c in children:
            self.assertEqual(c.wait(timeout=30), 0)
        with open(log) as f:
            self.assertEqual(f.read().split(), list("ABCD"))
        self.assertEqual(self.tickets(), [])

    def test_gone_waiter_skipped(self):
        os.makedirs(self.queue, exist_ok=True)
        stale = os.path.join(self.queue, "%020d-%08d-dead.ticket" % (1, 99999))
        open(stale, "w").close()  # nobody holds it open: its waiter has gone
        with self.reserve(2):
            self.assertFalse(os.path.exists(stale))

    def test_live_waiter_first(self):
        with subprocess.Popen([sys.executable, "-I", __file__, self.queue, "ticket"], text=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
            try:
                self.assertEqual(child.stdout.readline().strip(), "held")
                with self.assertRaises(TimeoutError):
                    with self.reserve(0.3):
                        self.fail("went before an older live waiter")
                self.assertEqual(len(self.tickets()), 1)  # ours went with the timeout, theirs stays
                self.assertEqual(len(game_slot.waiting(self.name)), 1)
                child.stdin.write("\n")
                child.stdin.flush()
                self.assertEqual(child.wait(timeout=5), 0)
            finally:
                if child.poll() is None:
                    child.kill()
        with self.reserve(2):
            pass

    def test_slow_process_list_retried(self):
        answers = iter([subprocess.TimeoutExpired("tasklist.exe", 30), RuntimeError("No process list available"),
                        set()])

        def busy():
            a = next(answers)
            if isinstance(a, Exception):
                raise a
            return a
        with self.reserve(2, busy):
            self.assertIsNone(next(answers, None))
        with self.assertRaises(TimeoutError):  # failing every time is never idle
            with self.reserve(0.1, lambda: (_ for _ in ()).throw(subprocess.TimeoutExpired("tasklist.exe", 30))):
                self.fail("a failed process list counted as idle")

    def test_list_command(self):
        with patch.object(game_slot, "SLOT", self.name), patch.object(sys, "argv", ["slot", "--list"]):
            self.assertEqual(game_slot.main(), 0)

    def test_exception_and_command_status(self):
        with self.assertRaises(ValueError):
            with self.reserve():
                raise ValueError("test failed")
        args = ["slot", "--timeout", "2", "--", sys.executable, "-I", "-c", "raise SystemExit(13)"]
        with patch.object(game_slot, "SLOT", self.name), patch.object(game_slot, "game_pids", return_value=set()):
            with patch.object(sys, "argv", args):
                self.assertEqual(game_slot.main(), 13)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[2] in ("release", "abandon"):
        holder(*sys.argv[1:])
    elif len(sys.argv) == 5 and sys.argv[2] == "waiter":
        waiter(sys.argv[1], sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 3 and sys.argv[2] == "ticket":
        ticket_holder(sys.argv[1])
    else:
        unittest.main()

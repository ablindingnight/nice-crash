"""Offline tests for game_slot.py. Uses private mutex names and no game."""
from pathlib import Path
import os
import subprocess
import sys
from threading import Timer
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


@unittest.skipUnless(os.name == "nt", "Windows mutex")
class SlotTests(unittest.TestCase):
    def setUp(self):
        self.name = game_slot.SLOT + "." + uuid.uuid4().hex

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
    else:
        unittest.main()

"""Run offline with python -I tools/tests/race_summary_test.py."""
import runpy
import unittest
from pathlib import Path
from unittest.mock import Mock

summary = runpy.run_path(str(Path(__file__).with_name('race_summary.py')))


def block(retrace, seconds, value, workers):
    return f"""[ft] render thread busy {value:.1f} ms/frame; game waiting for it 1.0 ms/frame; presenting 0.0 ms
[ft] render parts ms/frame: draw calls 1.0, texture binds 1.0, vertices (draw code after state) 2.0, state 1.0, copies 0.1, resolves 0.2
[threads] retrace {retrace}, {seconds:.2f} s: game {value}% {workers}; the process's other threads 4%; all 100% (of one core)
[ft] retrace {retrace}: work 1.0 ms/frame
"""


class SummaryTest(unittest.TestCase):
    def test_whole_intervals(self):
        log = (block(2900, 1, 99, '') + block(3020, 1, 99, '') +
               block(3140, 2, 10, 'vertex-worker 20% vertex-worker 10%') +
               block(3320, 3, 20, '') + block(3450, 1, 99, ''))
        seconds, count, cpu, ms = summary['windows'](log, 3000, 3320)
        self.assertEqual((seconds, count), (5, 2))
        self.assertEqual(cpu['game'], 16)
        self.assertEqual(cpu['vertex-worker'], 12)
        self.assertEqual(cpu['other'], 4)
        self.assertEqual(ms['render'], 15)
        self.assertEqual(ms['vertex'], 2)

    def test_menu_only(self):
        with self.assertRaisesRegex(ValueError, 'no complete'):
            summary['windows'](block(120, 2, 10, '') * 2, 4200, 7200)

    def test_missing_second_picture(self):
        path = Mock(stem='example')
        picture = path.with_name.return_value
        picture.name = 'example_7000.bmp'
        picture.is_file.side_effect = [True, False]
        picture.stat.return_value.st_size = 100
        with self.assertRaisesRegex(ValueError, 'example_7000.bmp'):
            summary['summarize'](path, True)
        path.with_name.assert_called_with('example_7000.bmp')


if __name__ == '__main__':
    unittest.main()

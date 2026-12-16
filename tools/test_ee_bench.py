"""Small synthetic logs for tools/ee_bench.py. Run with python3 tools/test_ee_bench.py."""
from pathlib import Path
import tempfile
import unittest

from ee_bench import window


class Window(unittest.TestCase):
    def measure(self, *cores):
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / 'log'
            log.write_text(''.join(
                f'[ee:bench] vb={4000+i} frame={i} tick={10+i} instructions={i*100} '
                f'cycles={i*50} cpu={i}.000000' +
                (f' pinstructions={pair[0]} pcycles={pair[1]}' if pair else '') + '\n'
                for i, pair in enumerate(cores, 1)))
            return window(log, 1, len(cores))[1]

    def test_split(self):
        values = self.measure((50, 25), (125, 55))
        self.assertEqual(values[:4], [0.0001, 0.00005, 0.0001, 0.00005])
        self.assertEqual(values[5:], [75, 0.4, 0.8])

    def test_one_kind_of_core(self):
        self.assertEqual(self.measure((50, 25), (50, 25))[5:], [0, None, 0.5])
        self.assertEqual(self.measure((50, 25), (150, 75))[5:], [100, 0.5, None])

    def test_missing_or_inconsistent(self):
        for pairs in [(None, None), ((0, 0), (0, 0)), ((50, 25), None),
                      ((50, 25), (49, 25), (150, 50)), ((50, 25), (151, 60))]:
            with self.subTest(pairs):
                result = self.measure(*pairs)
                self.assertEqual(result[:2], [0.0001, 0.00005])
                self.assertEqual(result[5:], [None, None, None])


if __name__ == '__main__':
    unittest.main()

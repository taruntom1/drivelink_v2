from pathlib import Path
import tempfile
import unittest

from bench import read_json, write_json


class EvidenceTest(unittest.TestCase):
    def test_invalid_replacement_keeps_previous_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'report.json'
            write_json(path, {'name': 'café'})
            self.assertEqual(read_json(path), {'name': 'café'})
            with self.assertRaises(ValueError):
                write_json(path, {'measurement': float('nan')})
            self.assertEqual(read_json(path), {'name': 'café'})
            self.assertEqual(list(path.parent.iterdir()), [path])

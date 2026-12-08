"""The public repository must never route jobs to the private bench."""
from pathlib import Path
import unittest

import yaml


class HilWorkflowTests(unittest.TestCase):
    def test_public_workflows_do_not_name_the_bench_runner(self):
        directory = Path(__file__).resolve().parents[2] / '.github' / 'workflows'
        workflows = sorted(set(directory.glob('*.yaml')) | set(directory.glob('*.yml')))
        self.assertTrue(workflows)
        for path in workflows:
            with self.subTest(workflow=path.name):
                workflow = yaml.load(path.read_text(encoding='utf-8'), Loader=yaml.BaseLoader)
                self.assertNotIn('drivelink-bench', str(workflow))

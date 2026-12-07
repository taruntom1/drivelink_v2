import unittest

from bench import STACK_MIN, stacks


class StacksTest(unittest.TestCase):
    def test_keeps_the_minimum_and_ignores_noise(self):
        raw = ('I (1) Stack high-water: main 3400 bytes free\n'
               'unrelated task report\n'
               'Stack high-water: main 2000 bytes free\r\n'
               'Stack high-water: core_cfg 2200 bytes free\n'
               'Stack high-water: main 2900 bytes free\n'
               'Stack high-water: diag\n200 bytes free\n')
        self.assertEqual(stacks.parse(raw), {'main': 2000, 'core_cfg': 2200})

    def test_names_missing_and_low_tasks(self):
        free = {'main': STACK_MIN, 'core_cfg': STACK_MIN + 1}
        stacks.require_free(free, ['core_cfg'])
        with self.assertRaises(AssertionError) as raised:
            stacks.require_free(free, ['main', 'diag', 'core_cfg'])
        self.assertEqual(raised.exception.args[0],
                         ('stack high-water gate', 'missing', ['diag'], 'low', {'main': STACK_MIN}))

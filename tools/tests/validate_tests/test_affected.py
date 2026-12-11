"""Tests for --affected path filtering, CI_JOBS, and CI workflow consistency."""
import io
import json
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from unittest import mock

from ._helpers import Output
from validation import checks, ci_affected, cli, config


class AffectedTest(unittest.TestCase):
    """--affected: the real CHECKS, CI_JOBS, and CI_MATRICES against a scratch repo."""
    AUX_MOTOR_FILES = ('firmware/components/cascade/src/cascade.cpp',
                       'firmware/components/pid/include/pid_kernel.hpp',
                       'firmware/components/velocity_estimator/src/velocity_estimator.cpp')
    FILES = ('firmware/targets/esp32s3/main/app.cpp', 'firmware/components/core/core.cpp', 'protocol/frame.h',
             'firmware/targets/esp32s3/notices/notices.json', 'firmware/targets/esp32s3/partitions.csv',
             'firmware/test/uart_comm/main/test_uart_comm_main.cpp',
             'protocol/defs/core.yaml', 'host/gui/main.cpp', 'host/ros/node.cpp', 'docs/development.md',
             'guide/index.md', 'plans/status.md', '.claude/skill.md', '.github/workflows/ci.yml',
             'tools/validate.py', 'tools/validation/config.py', 'tools/setup_linux.sh', 'tools/setup_windows.py',
             'tools/apt_repo.py', 'tools/package_fw.py', 'tools/ci.Dockerfile', 'tools/ros.Dockerfile',
             'README.md', 'host/test/installed_packages_smoke.py',
             'aux_controller/common/src/channel_bank.cpp', 'aux_controller/test/native/test_x.cpp',
             'aux_controller/test/support/src/fake_bus.cpp', 'aux_controller/targets/esp32s3/main/app_main.cpp',
             'firmware/platforms/esp_idf/motor_hal/src/esp_motor.cpp', 'firmware/components/core/src/core.cpp',
             'firmware/components/core_os/include/core_os/clock.hpp', 'hwcaps/src/checker.cpp',
             'hwcaps/defs/boards/esp32s3_devkit.yaml',
             'firmware/platforms/stm32/boot/src/handoff.cpp',
             'firmware/targets/stm32h723/app/main.cpp',
             'firmware/targets/stm32h723/notices/notices.json',
             'vendor/cmsis_core/Include/core_cm7.h',
             *AUX_MOTOR_FILES)
    EVERYTHING = [check.name for check in checks.CHECKS]

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        patch = mock.patch.object(config, 'ROOT', self.root)
        patch.start()
        self.addCleanup(patch.stop)
        self.git('init', '-q')
        for name in self.FILES:
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            (self.root / name).write_text('v1')
        self.git('add', '.')
        self.git('commit', '-q', '-m', 'base')
        self.git('tag', 'base')

    def git(self, *args):
        subprocess.run(['git', '-c', 'user.name=test', '-c', 'user.email=test@example.com', *args],
                       cwd=self.root, check=True, capture_output=True)

    def change(self, *names):
        for name in names:
            (self.root / name).write_text('v2')
        self.git('commit', '-q', '-am', 'change')
        selected_checks, own, reason = ci_affected.affected('base')
        return selected_checks, ci_affected.ci_jobs(selected_checks, own), reason

    def run_cli(self, *args):
        out, err = Output(), io.StringIO()
        with mock.patch('sys.stdout', out), mock.patch('sys.stderr', err):
            code = cli.main(['--affected', *args])
        self.assertEqual(code, 0)
        return json.loads(out.getvalue()), err.getvalue()

    def running(self, jobs):
        return {job for job, on in jobs.items() if on}

    def test_plans_and_skills_select_nothing(self):
        selected_checks, jobs, _ = self.change('plans/status.md', '.claude/skill.md')
        self.assertEqual(selected_checks, [])
        self.assertEqual(self.running(jobs), set())

    def test_docs_select_only_gen(self):
        selected_checks, jobs, _ = self.change('docs/development.md', 'README.md')
        self.assertEqual(selected_checks, ['gen'])
        self.assertEqual(self.running(jobs), {'native-tests'})

    def test_firmware_app_selects_the_firmware_builds(self):
        selected_checks, jobs, _ = self.change('firmware/targets/esp32s3/main/app.cpp')
        self.assertEqual(selected_checks, ['gen', 'fw-s3', 'fw-nolog', 'fw-s3-package'])
        self.assertEqual(self.running(jobs), {'native-tests', 'firmware', 'firmware-package'})

    def test_s3_partition_table_also_selects_hil_unit(self):
        selected_checks, _, _ = self.change('firmware/targets/esp32s3/partitions.csv')
        self.assertEqual(selected_checks, ['gen', 'hil-unit', 'fw-s3', 'fw-nolog', 'fw-s3-package'])

    def test_s3_notices_select_the_package_but_not_the_app(self):
        selected_checks, _, _ = self.change('firmware/targets/esp32s3/notices/notices.json')
        self.assertEqual(selected_checks, ['gen', 'fw-s3-package'])

    def test_uart_hil_app_selects_its_build(self):
        selected_checks, _, _ = self.change('firmware/test/uart_comm/main/test_uart_comm_main.cpp')
        self.assertEqual(selected_checks, ['gen', 'hil-unit', 'fw-s3-hil-app'])

    def test_firmware_components_reach_native_host_and_firmware(self):
        selected_checks, _, _ = self.change('firmware/components/core/core.cpp')
        for name in ('native', 'host-win', 'host-linux', 'agent', 'fw-s3', 'fw-nolog', 'fw-s3-hil-app', 'fw-s3-package'):
            self.assertIn(name, selected_checks)
        self.assertNotIn('guide', selected_checks)
        self.assertNotIn('ros-deb', selected_checks)

    def test_aux_native_tests_select_only_aux_native(self):
        selected_checks, jobs, _ = self.change('aux_controller/test/native/test_x.cpp')
        self.assertEqual(selected_checks, ['gen', 'aux-native'])
        self.assertEqual(self.running(jobs), {'native-tests'})

    def test_hwcaps_changes_reach_everything_that_links_it(self):
        # Core checks pins on the hwcaps board, libdrivelink links it and the
        # ROS packages ship it; the aux native tests build it strictly.
        selected_checks, _, _ = self.change('hwcaps/src/checker.cpp')
        for name in ('native', 'aux-native', 'host-win', 'host-linux', 'agent', 'deb', 'ros', 'ros-deb',
                     'ros-deb-install', 'fw-s3', 'fw-nolog', 'fw-h723'):
            self.assertIn(name, selected_checks)
        self.assertNotIn('guide', selected_checks)
        self.assertNotIn('fw-s3-hil-app', selected_checks)
        self.assertNotIn('aux-s3', selected_checks)

    def test_stm32_platform_h723_target_and_vendor_select_expected_checks(self):
        selected_checks, jobs, _ = self.change('firmware/platforms/stm32/boot/src/handoff.cpp')
        self.assertEqual(selected_checks, ['gen', 'native', 'fw-h723'])
        self.assertTrue(jobs['native-tests'])
        self.assertTrue(jobs['fw-h723'])

        self.git('reset', '-q', '--hard', 'base')
        selected_checks, jobs, _ = self.change('firmware/targets/stm32h723/app/main.cpp')
        self.assertEqual(selected_checks, ['gen', 'fw-h723'])
        self.assertTrue(jobs['fw-h723'])

        self.git('reset', '-q', '--hard', 'base')
        selected_checks, jobs, _ = self.change('firmware/targets/stm32h723/notices/notices.json')
        self.assertEqual(selected_checks, ['gen'])
        self.assertFalse(jobs['fw-h723'])

        self.git('reset', '-q', '--hard', 'base')
        selected_checks, jobs, _ = self.change('vendor/cmsis_core/Include/core_cm7.h')
        self.assertEqual(selected_checks, ['gen', 'fw-h723'])
        self.assertTrue(jobs['fw-h723'])

    def test_native_and_fw_h723_declare_expected_inputs(self):
        by_name = {c.name: c for c in checks.CHECKS}
        self.assertIn('firmware/platforms/stm32', by_name['native'].inputs)
        self.assertEqual(
            by_name['fw-h723'].inputs,
            (config.FW_H723, f':(exclude){config.FW_H723}/notices', 'firmware/platforms/stm32',
             'vendor', 'hwcaps', 'cmake', 'VERSION', 'tools/setup_linux.sh', *checks.VALIDATE_INPUTS),
        )

    def test_board_files_select_the_bench_inventory_tests(self):
        # hil-unit checks the bench inventory against the S3 board's pin table.
        selected_checks, _, _ = self.change('hwcaps/defs/boards/esp32s3_devkit.yaml')
        self.assertIn('hil-unit', selected_checks)

    def test_aux_test_support_also_selects_native(self):
        # DriveLink's aux link node is tested against the aux test harness in
        # native.
        selected_checks, _, _ = self.change('aux_controller/test/support/src/fake_bus.cpp')
        self.assertEqual(selected_checks, ['gen', 'native', 'aux-native'])

    def test_aux_s3_target_selects_its_build_and_aux_native(self):
        # aux-native tests the S3 board files and pure helpers.
        selected_checks, jobs, _ = self.change('aux_controller/targets/esp32s3/main/app_main.cpp')
        self.assertEqual(selected_checks, ['gen', 'aux-native', 'aux-s3'])
        self.assertEqual(self.running(jobs), {'native-tests', 'aux-s3'})

    def test_firmware_hals_select_the_aux_s3_build(self):
        selected_checks, _, _ = self.change('firmware/platforms/esp_idf/motor_hal/src/esp_motor.cpp')
        self.assertIn('aux-s3', selected_checks)
        self.assertIn('fw-s3', selected_checks)

    def test_motor_control_dependencies_select_both_aux_checks(self):
        for path in self.AUX_MOTOR_FILES:
            with self.subTest(path=path):
                self.git('switch', '--detach', 'base')
                selected_checks, jobs, _ = self.change(path)
                self.assertIn('aux-native', selected_checks)
                self.assertIn('aux-s3', selected_checks)
                self.assertTrue(jobs['native-tests'])
                self.assertTrue(jobs['aux-s3'])

    def test_clock_header_selects_the_aux_s3_build(self):
        selected_checks, jobs, _ = self.change('firmware/components/core_os/include/core_os/clock.hpp')
        self.assertIn('aux-s3', selected_checks)
        self.assertNotIn('aux-native', selected_checks)
        self.assertTrue(jobs['aux-s3'])

    def test_other_firmware_components_skip_the_aux_s3_build(self):
        selected_checks, _, _ = self.change('firmware/components/core/src/core.cpp')
        self.assertNotIn('aux-s3', selected_checks)

    def test_aux_common_also_selects_the_checks_that_build_vdev(self):
        # vdev's bus.sim builds the aux common code (aux controller Phase 5b),
        # and the S3 aux target builds it too.
        selected_checks, jobs, _ = self.change('aux_controller/common/src/channel_bank.cpp')
        self.assertEqual(selected_checks, ['gen', 'native', 'aux-native', 'host-win', 'installer', 'host-linux',
                                           'agent', 'deb', 'apt-repo', 'ros', 'ros-jazzy', 'ros-deb-install', 'aux-s3'])
        self.assertNotIn('fw-s3', selected_checks)
        self.assertIn('native-tests', self.running(jobs))
        self.assertIn('host-windows-tests', self.running(jobs))
        self.assertIn('aux-s3', self.running(jobs))

    def test_protocol_selects_everything_but_the_guide(self):
        # M6 does not link protocol into fw-h723 yet (M7 adds protocol to fw-h723 inputs).
        selected_checks, _, _ = self.change('protocol/frame.h')
        self.assertEqual(selected_checks, [name for name in self.EVERYTHING if name not in ('guide', 'fw-h723')])

    def test_protocol_definitions_also_select_the_guide(self):
        selected_checks, _, _ = self.change('protocol/defs/core.yaml')
        self.assertEqual(selected_checks, [name for name in self.EVERYTHING if name != 'fw-h723'])

    def test_gui_selects_the_host_builds_and_packages_only(self):
        selected_checks, jobs, _ = self.change('host/gui/main.cpp')
        self.assertEqual(selected_checks, ['gen', 'host-win', 'installer', 'host-linux', 'deb', 'apt-repo',
                                           'ros-deb-install'])
        self.assertFalse(jobs['agent'])
        self.assertFalse(jobs['firmware'])
        self.assertFalse(jobs['firmware-package'])
        self.assertTrue(jobs['linux-install'])

    def test_ros_selects_the_ros_checks(self):
        selected_checks, _, _ = self.change('host/ros/node.cpp')
        self.assertEqual(selected_checks, ['gen', 'ros', 'ros-jazzy', 'ros-deb', 'ros-deb-install'])

    def test_the_workflow_or_validate_py_or_ci_dockerfile_select_everything(self):
        for name in ('.github/workflows/ci.yml', 'tools/validate.py', 'tools/validation/config.py',
                     'tools/ci.Dockerfile'):
            with self.subTest(name):
                selected_checks, jobs, reason = self.change(name)
                self.assertEqual(selected_checks, self.EVERYTHING)
                self.assertIn('every check', reason)
                self.assertTrue(all(jobs.values()))
                result, _ = self.run_cli('base')
                self.assertEqual(result['arches'], ['amd64'])
                result_full, _ = self.run_cli('base', '--full')
                self.assertEqual(result_full['arches'], ['amd64', 'arm64'])
                self.git('reset', '-q', '--hard', 'base')

    def test_setup_linux_and_ros_dockerfile_select_their_jobs(self):
        selected_checks, jobs, _ = self.change('tools/setup_linux.sh')
        self.assertIn('native', selected_checks)
        self.assertIn('aux-native', selected_checks)
        self.assertIn('host-linux', selected_checks)
        self.assertIn('ros', selected_checks)
        self.assertIn('fw-h723', selected_checks)
        for job in ('native-tests', 'host-linux-tests', 'agent', 'linux-package',
                    'linux-install', 'apt-repo', 'ros', 'ros-deb', 'apt-install',
                    'guide-preview', 'firmware-package', 'fw-h723'):
            self.assertTrue(jobs[job], job)
        for job in ('host-windows-tests', 'host-windows-package', 'firmware'):
            self.assertFalse(jobs[job], job)

        self.git('reset', '-q', '--hard', 'base')
        selected_checks, jobs, _ = self.change('tools/ros.Dockerfile')
        self.assertEqual(selected_checks, ['gen', 'ros', 'ros-jazzy', 'ros-deb', 'ros-deb-install'])
        self.assertTrue(jobs['ros'])
        self.assertTrue(jobs['ros-deb'])
        self.assertTrue(jobs['apt-install'])
        self.assertFalse(jobs['host-linux-tests'])
        self.assertFalse(jobs['agent'])
        self.assertFalse(jobs['firmware'])

    def test_a_job_s_own_inputs_select_it_and_its_needs(self):
        selected_checks, jobs, _ = self.change('host/test/installed_packages_smoke.py')
        self.assertNotIn('deb', selected_checks)  # the deb check excludes host/test
        self.assertTrue(jobs['linux-install'])
        self.assertTrue(jobs['linux-package'])

    def test_a_job_pulls_in_the_jobs_it_needs(self):
        selected_checks, jobs, _ = self.change('guide/index.md')
        self.assertEqual(selected_checks, ['gen', 'guide'])
        self.assertEqual(self.running(jobs), {'native-tests', 'guide-preview', 'host-linux-tests',
                                              'firmware-package', 'apt-repo', 'linux-package', 'ros-deb'})

    def test_setup_windows_selects_windows_jobs(self):
        selected_checks, jobs, _ = self.change('tools/setup_windows.py')
        self.assertEqual(selected_checks, ['gen', 'host-win', 'installer'])
        self.assertTrue(jobs['host-windows-tests'])
        self.assertTrue(jobs['host-windows-package'])

    def test_apt_repo_and_package_fw_select_guide_preview(self):
        selected_checks, jobs, _ = self.change('tools/apt_repo.py')
        self.assertIn('apt-repo', selected_checks)
        self.assertTrue(jobs['guide-preview'])

        self.git('reset', '-q', '--hard', 'base')
        selected_checks, jobs, _ = self.change('tools/package_fw.py')
        self.assertIn('fw-s3-package', selected_checks)
        self.assertTrue(jobs['firmware-package'])
        self.assertTrue(jobs['guide-preview'])

    def test_only_commits_count(self):
        (self.root / 'firmware/targets/esp32s3/main/app.cpp').write_text('uncommitted')
        self.assertEqual(ci_affected.affected('base')[0], [])

    def test_changes_on_the_base_after_the_fork_do_not_count(self):
        self.git('checkout', '-q', '-b', 'topic')
        self.change('docs/development.md')
        self.git('checkout', '-q', '-B', 'main', 'base')
        self.change('firmware/targets/esp32s3/main/app.cpp')
        self.git('checkout', '-q', 'topic')
        self.assertEqual(ci_affected.affected('main')[0], ['gen'])

    def test_no_revision_or_a_git_error_selects_everything(self):
        self.assertEqual(ci_affected.affected(None)[0], self.EVERYTHING)
        selected_checks, _, reason = ci_affected.affected('no-such-revision')
        self.assertEqual(selected_checks, self.EVERYTHING)
        self.assertIn('git diff failed', reason)

        for args in ((), ('no-such-revision',)):
            with self.subTest(args=args), mock.patch.object(config, 'GROUPS', True):
                result, err = self.run_cli(*args)
                self.assertEqual(result['checks'], self.EVERYTHING)
                self.assertTrue(all(result['jobs'].values()))
                self.assertEqual(result['arches'], ['amd64', 'arm64'])
                for job in ci_affected.CI_MATRICES:
                    self.assertEqual(len(result['matrices'][job]['include']), 4)
                if args:
                    self.assertIn('::warning::validate.py --affected: git diff failed', err)

    def test_the_cli_prints_one_json_line_and_filters_pr_matrices_to_amd64(self):
        self.change('firmware/targets/esp32s3/main/app.cpp')
        result, err = self.run_cli('base')
        self.assertEqual(result['checks'], ['gen', 'fw-s3', 'fw-nolog', 'fw-s3-package'])
        self.assertTrue(result['jobs']['firmware'])
        self.assertTrue(result['jobs']['firmware-package'])
        self.assertFalse(result['jobs']['agent'])
        self.assertEqual(result['arches'], ['amd64'])
        for job in ci_affected.CI_MATRICES:
            cells = result['matrices'][job]['include']
            self.assertEqual(len(cells), 2)
            self.assertTrue(all(cell['arch'] == 'amd64' for cell in cells))
        self.assertIn('Affected checks', err)
        self.assertIn('CI architectures: amd64', err)

    def test_full_selects_every_check_and_job_on_every_arch(self):
        self.change('firmware/targets/esp32s3/main/app.cpp')
        result, err = self.run_cli('base', '--full')
        self.assertEqual(result['checks'], self.EVERYTHING)
        self.assertTrue(all(result['jobs'].values()))
        self.assertEqual(result['arches'], ['amd64', 'arm64'])
        for job in ci_affected.CI_MATRICES:
            cells = result['matrices'][job]['include']
            self.assertEqual(len(cells), 4)
            self.assertEqual({cell['arch'] for cell in cells}, {'amd64', 'arm64'})
        self.assertIn('CI architectures: amd64, arm64', err)
        self.assertIn('ci:full: every check', err)

    def test_full_ignores_an_untouched_branch(self):
        result, _ = self.run_cli('base', '--full')
        self.assertEqual(result['checks'], self.EVERYTHING)
        self.assertTrue(all(result['jobs'].values()))
        plain, _ = self.run_cli('base')
        self.assertFalse(any(plain['jobs'].values()))


class CiJobsTest(unittest.TestCase):
    """CI_JOBS and CI_MATRICES against .github/workflows/ci.yml, so they cannot drift."""
    TAG_ONLY = "startsWith(github.ref, 'refs/tags/v')"
    PROFILED_IMAGE_JOBS = {
        'native-tests', 'apt-repo', 'host-linux-tests', 'agent',
        'linux-package', 'ros', 'ros-deb', 'fw-h723',
    }

    @classmethod
    def setUpClass(cls):
        try:
            import yaml
        except ImportError:
            raise unittest.SkipTest('PyYAML is missing') from None
        workflow = config.ROOT / '.github/workflows/ci.yml'
        doc = yaml.safe_load(workflow.read_text(encoding='utf-8'))
        cls.on = doc.get(True) or doc.get('on') or {}
        cls.jobs = doc['jobs']
        cls.filtered = {job: spec for job, spec in cls.jobs.items()
                        if job not in ('changes', 'images-build', 'images')
                        and cls.TAG_ONLY not in str(spec.get('if', ''))}

    @staticmethod
    def needs(spec):
        needs = spec.get('needs', [])
        return [needs] if isinstance(needs, str) else list(needs)

    def validated_checks(self, spec):
        """The checks the job's steps pass to `validate.py --only`, matrix values expanded."""
        matrix = spec.get('strategy', {}).get('matrix', {})
        include = matrix.get('include', []) if isinstance(matrix, dict) else []
        found = set()
        for step in spec.get('steps', []):
            for line in str(step.get('run', '')).splitlines():
                _, sep, rest = line.partition('validate.py --only ')
                if not sep:
                    continue
                for word in rest.split():
                    if word == '${{':
                        continue
                    if word.startswith('matrix.'):
                        found.update(entry[word.removeprefix('matrix.')] for entry in include)
                    elif word != '}}':
                        found.add(word)
        return found

    def test_every_filtered_job_is_in_the_table(self):
        self.assertEqual(set(self.filtered), set(ci_affected.CI_JOBS))

    def test_needs_match_and_start_with_changes(self):
        for job, spec in self.filtered.items():
            with self.subTest(job):
                needs = set(self.needs(spec))
                self.assertIn('changes', needs)
                if job in self.PROFILED_IMAGE_JOBS:
                    self.assertIn('images', needs)
                    self.assertEqual(needs - {'changes', 'images'}, set(ci_affected.CI_JOBS[job].needs))
                else:
                    self.assertNotIn('images', needs)
                    self.assertEqual(needs - {'changes'}, set(ci_affected.CI_JOBS[job].needs))

    def test_each_job_is_gated_on_its_flag(self):
        descendants = self.PROFILED_IMAGE_JOBS | {'linux-install', 'apt-install', 'guide-preview'}
        for job, spec in self.filtered.items():
            with self.subTest(job):
                flag = f"fromJSON(needs.changes.outputs.run).jobs['{job}']"
                if job in descendants:
                    direct = [n for n in self.needs(spec) if n not in ('changes', 'images')]
                    dep_checks = ''.join(f"needs.{n}.result == 'success' && " for n in direct)
                    self.assertEqual(
                        spec.get('if'),
                        f"always() && !failure() && !cancelled() && needs.changes.result == 'success' && {dep_checks}{flag}",
                    )
                else:
                    self.assertEqual(spec.get('if'), flag)

    def test_the_table_names_the_checks_each_job_runs(self):
        for job, spec in self.filtered.items():
            with self.subTest(job):
                expected = set(ci_affected.CI_JOBS[job].checks)
                found = self.validated_checks(spec)
                if not found:  # a job that tests what a job it needs built
                    found = {name for need in ci_affected.CI_JOBS[job].needs
                             for name in ci_affected.CI_JOBS[need].checks}
                self.assertEqual(found, expected)

    def test_a_job_s_own_inputs_are_what_its_steps_run(self):
        # Artifact-only inputs come from an upstream job's artifact rather than a direct invocation here.
        artifact_inputs = {('guide-preview', 'tools/package_fw.py')}
        for job, spec in ci_affected.CI_JOBS.items():
            script = '\n'.join(str(step.get('run', '')) for step in self.jobs[job]['steps'])
            for path in spec.inputs:
                with self.subTest(job=job, path=path):
                    if (job, path) not in artifact_inputs:
                        self.assertIn(path, script)
                    self.assertTrue((config.ROOT / path).is_file())

    def test_every_script_run_by_a_job_or_its_actions_selects_that_job(self):
        import yaml
        script_re = re.compile(r'(?:tools|host|firmware)/[A-Za-z0-9_./-]+\.(?:py|sh)')
        action_steps = {}
        for action_yml in (config.ROOT / '.github/actions').glob('*/action.yml'):
            doc = yaml.safe_load(action_yml.read_text(encoding='utf-8'))
            action_steps[f'./.github/actions/{action_yml.parent.name}'] = [
                (str(s.get('if', '')), set(script_re.findall(str(s.get('run', '')))))
                for s in doc.get('runs', {}).get('steps', [])
            ]

        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            subprocess.run(['git', 'init', '-q'], cwd=root, check=True, capture_output=True)
            all_scripts = set()
            job_scripts = {}
            for job, spec in self.filtered.items():
                is_win_job = 'windows' in str(spec.get('runs-on', '')).lower()
                scripts = set()
                for step in spec.get('steps', []):
                    scripts.update(script_re.findall(str(step.get('run', ''))))
                    uses = str(step.get('uses', ''))
                    for cond, found in action_steps.get(uses, ()):
                        if "runner.os == 'Windows'" in cond and not is_win_job:
                            continue
                        if "runner.os != 'Windows'" in cond and is_win_job:
                            continue
                        scripts.update(found)
                job_scripts[job] = scripts
                all_scripts.update(scripts)
            for rel in sorted(all_scripts):
                (root / rel).parent.mkdir(parents=True, exist_ok=True)
                (root / rel).write_text('v1', encoding='utf-8')
            subprocess.run(['git', '-c', 'user.name=t', '-c', 'user.email=t@e', 'add', '.'],
                           cwd=root, check=True, capture_output=True)
            subprocess.run(['git', '-c', 'user.name=t', '-c', 'user.email=t@e', 'commit', '-q', '-m', 'base'],
                           cwd=root, check=True, capture_output=True)
            subprocess.run(['git', 'tag', 'base'], cwd=root, check=True, capture_output=True)

            with mock.patch.object(config, 'ROOT', root):
                for job, scripts in job_scripts.items():
                    for rel in sorted(scripts):
                        with self.subTest(job=job, script=rel):
                            (root / rel).write_text('v2', encoding='utf-8')
                            subprocess.run(['git', '-c', 'user.name=t', '-c', 'user.email=t@e',
                                            'commit', '-q', '-am', 'edit'],
                                           cwd=root, check=True, capture_output=True)
                            selected_checks, own, _ = ci_affected.affected('base')
                            jobs = ci_affected.ci_jobs(selected_checks, own)
                            self.assertTrue(jobs[job], f'changing {rel} did not select {job}')
                            subprocess.run(['git', 'reset', '-q', '--hard', 'base'],
                                           cwd=root, check=True, capture_output=True)

    def test_every_check_but_the_local_only_ones_runs_in_ci(self):
        in_ci = {name for spec in ci_affected.CI_JOBS.values() for name in spec.checks}
        self.assertEqual(in_ci, {check.name for check in checks.CHECKS} - {'ros-jazzy', 'fw-s3'})

    def test_firmware_matrix_drops_fw_and_release_keeps_firmware(self):
        include = self.jobs['firmware']['strategy']['matrix']['include']
        self.assertEqual([entry['check'] for entry in include], ['fw-nolog', 'fw-s3-hil-app'])
        release_needs = self.needs(self.jobs['release'])
        self.assertIn('firmware', release_needs)
        self.assertIn('firmware-package', release_needs)

    def test_matrix_jobs_read_dynamic_matrices_and_apt_repo_reads_arches(self):
        for job in ci_affected.CI_MATRICES:
            with self.subTest(job=job):
                self.assertEqual(self.jobs[job]['strategy']['matrix'],
                                 f"${{{{ fromJSON(needs.changes.outputs.run).matrices['{job}'] }}}}")
        apt_steps = self.jobs['apt-repo']['steps']
        build_step = next(step for step in apt_steps if 'DRIVELINK_APT_DEBS' in step.get('env', {}))
        self.assertEqual(build_step['env']['DRIVELINK_APT_ARCHES'],
                         '${{ join(fromJSON(needs.changes.outputs.run).arches, \',\') }}')

    def test_the_changes_job_and_triggers_cover_every_pr_and_ci_full(self):
        self.assertEqual(self.on['pull_request']['types'], ['opened', 'synchronize', 'reopened', 'labeled'])
        self.assertIn('workflow_dispatch', self.on)
        self.assertIn('schedule', self.on)
        changes = self.jobs['changes']
        self.assertIn("github.event.label.name == 'ci:full'", str(changes.get('if', '')))
        raw_ci = (config.ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
        self.assertIn("github.event.label.name != 'ci:full'", raw_ci)
        self.assertGreater(changes.get('timeout-minutes', 0), 0)
        self.assertIn('run', changes['outputs'])
        checkout = next(step for step in changes['steps'] if str(step.get('uses', '')).startswith('actions/checkout'))
        self.assertEqual(checkout['with']['fetch-depth'], 0)
        script = '\n'.join(str(step.get('run', '')) for step in changes['steps'])
        env_text = '\n'.join(str(step.get('env', '')) for step in changes['steps'])
        self.assertIn('--affected', script)
        self.assertIn('--full', script)
        self.assertIn('ci:full', env_text)
        self.assertNotIn('aux_controller', script)
        for job, spec in self.jobs.items():
            if self.TAG_ONLY in str(spec.get('if', '')) and job not in ('images-build', 'images'):
                self.assertNotIn('changes', self.needs(spec), job)
        release_needs = self.needs(self.jobs['release'])
        self.assertIn('ros', release_needs)
        self.assertIn("needs.ros.result == 'success'", str(self.jobs['release'].get('if', '')))
        self.assertIn('aux-s3', release_needs)
        self.assertIn("needs.aux-s3.result == 'success'", str(self.jobs['release'].get('if', '')))

"""Tests for prebuilt CI image hashing, GHCR manifest inspection, and ci.yml wiring."""
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from ._helpers import Output, parse_yaml_subset
from validation import ci_images, cli, config


class CiImagesTest(unittest.TestCase):
    """Prebuilt CI image hashing, GHCR manifest inspection, and ci.yml wiring (stdlib only)."""
    PROFILED_JOBS = {
        'native-tests', 'apt-repo', 'host-linux-tests', 'agent',
        'linux-package', 'ros', 'ros-deb', 'fw-h723',
    }
    STOCK_CONTAINER_JOBS = {
        'linux-install': 'ubuntu:',
        'apt-install': 'ros:',
        'firmware': 'espressif/idf:',
        'firmware-package': 'espressif/idf:',
    }
    STOCK_RUNNER_JOBS = {'guide-preview', 'release', 'apt-publish', 'guide-deploy'}

    def test_ci_image_hash_and_ref_normalize_crlf_and_scope_files(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'tools').mkdir()
            (root / 'tools/setup_linux.sh').write_bytes(b'#!/bin/sh\necho hi\n')
            (root / 'tools/ci.Dockerfile').write_bytes(b'FROM ubuntu:26.04\n')
            (root / 'tools/ros.Dockerfile').write_bytes(b'FROM ros:jazzy\n')
            with mock.patch.object(config, 'ROOT', root):
                ci_h1 = ci_images.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12')
                ros_h1 = ci_images.ci_image_hash('tools/ros.Dockerfile', epoch='2026-12')
                self.assertEqual(len(ci_h1), 12)
                self.assertRegex(ci_h1, r'^[0-9a-f]{12}$')

                # Monthly epoch rotation changes the hash; explicit epoch is deterministic.
                self.assertEqual(ci_images.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12'), ci_h1)
                self.assertNotEqual(ci_images.ci_image_hash('tools/ci.Dockerfile', epoch='2027-01'), ci_h1)

                # CRLF normalization produces identical hashes.
                (root / 'tools/ci.Dockerfile').write_bytes(b'FROM ubuntu:26.04\r\n')
                self.assertEqual(ci_images.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12'), ci_h1)

                # Changing ros.Dockerfile affects only ros.Dockerfile, not ci.Dockerfile.
                (root / 'tools/ros.Dockerfile').write_bytes(b'FROM ros:lyrical\n')
                self.assertEqual(ci_images.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12'), ci_h1)
                self.assertNotEqual(ci_images.ci_image_hash('tools/ros.Dockerfile', epoch='2026-12'), ros_h1)

                # Changing setup_linux.sh rotates both.
                (root / 'tools/setup_linux.sh').write_bytes(b'#!/bin/sh\necho v2\n')
                self.assertNotEqual(ci_images.ci_image_hash('tools/ci.Dockerfile', epoch='2026-12'), ci_h1)
                spec = ci_images.CI_IMAGES[0]
                ref = ci_images.ci_image_ref(spec, 'TarunTom1', epoch='2026-12')
                self.assertTrue(ref.startswith('ghcr.io/taruntom1/drivelink-ci:base-ubuntu-26.04-'))

    def test_ci_image_manifest_arches_parses_index_single_and_errors(self):
        seen_headers = []

        def fake_fetch_index(url, headers):
            seen_headers.append((url, headers))
            if 'ghcr.io/token' in url:
                return 200, json.dumps({'token': 'tok'}).encode()
            return 200, json.dumps({
                'manifests': [
                    {'platform': {'os': 'linux', 'architecture': 'amd64'}},
                    {'platform': {'os': 'linux', 'architecture': 'arm64'}},
                    {'platform': {'os': 'unknown', 'architecture': 'unknown'}},
                ],
            }).encode()

        arches = ci_images.ci_image_manifest_arches('TarunTom1', 'host-ubuntu-26.04-abc',
                                                    token='ghs_secret', fetch=fake_fetch_index)
        self.assertEqual(arches, {'amd64', 'arm64'})
        self.assertTrue(seen_headers[0][1]['Authorization'].startswith('Basic '))
        self.assertEqual(seen_headers[1][1]['Authorization'], 'Bearer tok')

        def fake_fetch_single(url, headers):
            if 'ghcr.io/token' in url:
                self.assertNotIn('Authorization', headers)
                return 200, json.dumps({'token': 'anon'}).encode()
            if '/manifests/' in url:
                return 200, json.dumps({'config': {'digest': 'sha256:1234'}}).encode()
            return 200, json.dumps({'os': 'linux', 'architecture': 'amd64'}).encode()

        self.assertEqual(ci_images.ci_image_manifest_arches('taruntom1', 'base-tag', fetch=fake_fetch_single),
                         {'amd64'})

        # 401/403 on authenticated token request falls back to anonymous token fetch.
        token_attempts = []

        def fake_fetch_anon_fallback(url, headers):
            if 'ghcr.io/token' in url:
                token_attempts.append('Authorization' in headers)
                if 'Authorization' in headers:
                    return 403, b''
                return 200, json.dumps({'token': 'anon2'}).encode()
            return 404, b''

        self.assertEqual(
            ci_images.ci_image_manifest_arches('taruntom1', 'missing', token='bad', fetch=fake_fetch_anon_fallback),
            set(),
        )
        self.assertEqual(token_attempts, [True, False])

        # Only HTTP 404 returns empty set; network/5xx/malformed responses raise GhcrError.
        def fake_404(url, headers):
            if 'ghcr.io/token' in url:
                return 200, json.dumps({'token': 'anon'}).encode()
            return 404, b''

        self.assertEqual(ci_images.ci_image_manifest_arches('taruntom1', 'missing', fetch=fake_404), set())
        for err_fetch in (
            lambda u, h: (0, b''),
            lambda u, h: (502, b'bad gateway'),
            lambda u, h: (200, json.dumps({'token': 'anon'}).encode()) if 'token' in u else (500, b'err'),
            lambda u, h: (200, b'not-json'),
        ):
            with self.assertRaises(config.GhcrError):
                ci_images.ci_image_manifest_arches('taruntom1', 'err', fetch=err_fetch)

    def test_ci_missing_images_scopes_selected_jobs_and_rebuilds_incomplete_multiarch(self):
        checked = []

        def fake_check(owner, tag):
            checked.append(tag)
            if tag.startswith('host-'):
                return {'amd64'}  # missing arm64 -> rebuild both amd64 and arm64 when allow_push=True
            if tag.startswith('base-'):
                return {'amd64'}
            return set()

        result = ci_images.ci_missing_images(
            'taruntom1',
            selected_jobs={'native-tests': True, 'host-linux-tests': True, 'ros': False},
            check_arches=fake_check,
            allow_push=True,
            epoch='2026-12',
        )
        self.assertEqual(len(checked), 2)
        self.assertTrue(result['build_images'])
        builds = result['missing_builds']['include']
        self.assertEqual([(b['key'], b['arch'], b['runner']) for b in builds], [
            ('image-host', 'amd64', 'ubuntu-latest'),
            ('image-host', 'arm64', 'ubuntu-24.04-arm'),
        ])
        self.assertEqual([m['key'] for m in result['missing_manifests']], ['image-host'])

        # An amd64-only PR does not fail or fall back when only arm64 is missing on GHCR.
        pr_amd64 = ci_images.ci_missing_images(
            'taruntom1',
            selected_jobs={'native-tests': True, 'host-linux-tests': True},
            selected_arches=['amd64'],
            check_arches=fake_check,
            allow_push=False,
            epoch='2026-12',
        )
        self.assertFalse(pr_amd64['build_images'])
        self.assertTrue(pr_amd64['images']['image-host'].startswith('ghcr.io/'))

        # A PR missing its required arch falls back cleanly to the stock image without pushing.
        pr_fallback = ci_images.ci_missing_images(
            'taruntom1',
            selected_jobs={'native-tests': True, 'host-linux-tests': True},
            selected_arches=['amd64'],
            check_arches=lambda owner, tag: set(),
            allow_push=False,
            epoch='2026-12',
        )
        self.assertFalse(pr_fallback['build_images'])
        self.assertEqual(pr_fallback['images']['image-base'], 'ubuntu:26.04')
        self.assertEqual(pr_fallback['images']['image-host'], 'ubuntu:26.04')

        # --stock emits stock images without querying GHCR.
        called = []
        stock_res = ci_images.ci_missing_images(
            'taruntom1',
            check_arches=lambda owner, tag: called.append(tag) or set(),
            stock=True,
        )
        self.assertEqual(called, [])
        self.assertFalse(stock_res['build_images'])
        self.assertEqual(stock_res['images']['image-base'], 'ubuntu:26.04')
        self.assertEqual(stock_res['images']['image-ros-jazzy'], 'ros:jazzy')

        complete = ci_images.ci_missing_images(
            'taruntom1',
            selected_jobs={'native-tests': True},
            check_arches=lambda owner, tag: {'amd64'},
            epoch='2026-12',
        )
        self.assertFalse(complete['build_images'])
        self.assertEqual(complete['missing_builds'], {'include': []})
        self.assertEqual(complete['missing_manifests'], [])

    def test_ci_images_cli_prints_json(self):
        out = Output()
        with mock.patch('sys.stdout', out):
            code = cli.main(['--ci-images', '--owner', 'TarunTom1', '--image-epoch', '2026-12'])
        self.assertEqual(code, 0)
        payload = json.loads(out.getvalue())
        self.assertEqual(set(payload['images']), {spec.key for spec in ci_images.CI_IMAGES})

        out = Output()
        with mock.patch('sys.stdout', out):
            code = cli.main(['--ci-images', '--owner', 'TarunTom1', '--stock'])
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(out.getvalue())['images']['image-base'], 'ubuntu:26.04')

        out = Output()
        with mock.patch('sys.stdout', out), \
                mock.patch.object(ci_images, 'ci_image_manifest_arches', return_value={'amd64', 'arm64'}):
            code = cli.main([
                '--ci-images', '--owner', 'taruntom1', '--check-ghcr',
                '--jobs-json', json.dumps({'jobs': {'native-tests': True}, 'arches': ['amd64']}),
            ])
        self.assertEqual(code, 0)
        payload = json.loads(out.getvalue())
        self.assertFalse(payload['build_images'])

        err = io.StringIO()
        with mock.patch('sys.stderr', err), \
                mock.patch.object(ci_images, 'ci_image_manifest_arches', side_effect=config.GhcrError('boom')):
            code = cli.main([
                '--ci-images', '--owner', 'taruntom1', '--check-ghcr',
                '--jobs-json', json.dumps({'jobs': {'native-tests': True}}),
            ])
        self.assertEqual(code, 1)
        self.assertIn('boom', err.getvalue())

    def test_workflow_uses_prebuilt_images_and_keeps_stock_jobs_clean(self):
        raw_text = (config.ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
        ci = parse_yaml_subset(raw_text)
        jobs = ci['jobs']

        changes = jobs['changes']
        self.assertEqual(changes['permissions']['packages'], 'read')
        for spec in ci_images.CI_IMAGES:
            self.assertIn(spec.key, changes['outputs'])
        for out_key in ('build_images', 'missing_image_builds', 'missing_image_manifests'):
            self.assertIn(out_key, changes['outputs'])
        changes_run = '\n'.join(str(s.get('run', '')) for s in changes['steps'])
        self.assertIn('--ci-images', changes_run)
        self.assertIn('--check-ghcr', changes_run)
        self.assertIn('--allow-push', changes_run)
        self.assertIn('--stock', changes_run)

        for img_job in ('images-build', 'images'):
            self.assertEqual(jobs[img_job]['permissions']['packages'], 'write')
            self.assertGreater(int(jobs[img_job]['timeout-minutes']), 0)
            self.assertIn("github.event_name != 'pull_request'", str(jobs[img_job].get('if', '')))
            self.assertIn("!startsWith(github.ref, 'refs/tags/v')", str(jobs[img_job].get('if', '')))
        build_run = '\n'.join(str(s.get('run', '')) for s in jobs['images-build']['steps'])
        self.assertIn("'imagetools', 'inspect'", build_run)
        images_run = '\n'.join(str(s.get('run', '')) for s in jobs['images']['steps'])
        self.assertIn("'imagetools', 'inspect'", images_run)
        self.assertIn('imagetools', images_run)
        self.assertTrue(any("needs.images-build.result != 'success'" in str(s.get('if', ''))
                            for s in jobs['images']['steps']))

        for job in self.PROFILED_JOBS:
            spec = jobs[job]
            self.assertIn('needs.changes.outputs', spec.get('container', ''), job)
            steps = spec['steps']
            bootstrap = next((s for s in steps if s.get('name') == 'Bootstrap git for the checkout'), None)
            self.assertIsNotNone(bootstrap, job)
            self.assertIn("!startsWith(needs.changes.outputs", bootstrap.get('if', ''), job)
            self.assertIn("'ghcr.io/'", bootstrap.get('if', ''), job)
            script = '\n'.join(str(s.get('run', '')) for s in steps)
            self.assertIn('tools/setup_linux.sh --check', script, job)
            self.assertIn('tools/setup_linux.sh ', script, job)
            self.assertIn("startsWith(needs.changes.outputs", script, job)

        for job, prefix in self.STOCK_CONTAINER_JOBS.items():
            self.assertTrue(jobs[job].get('container', '').startswith(prefix), job)
            self.assertNotIn('images', str(jobs[job].get('needs', '')), job)
        for job in self.STOCK_RUNNER_JOBS:
            self.assertNotIn('container', jobs[job], job)
            self.assertNotIn('images', str(jobs[job].get('needs', '')), job)

        # Compute transitive descendants of `images` from ci.yml `needs:` (stdlib only).
        needs_map = {}
        current = None
        collecting = False
        buf = []
        for raw in raw_text.splitlines():
            stripped = raw.strip()
            if not stripped or stripped.startswith('#'):
                continue
            indent = len(raw) - len(raw.lstrip(' '))
            if indent == 2 and stripped.endswith(':'):
                current = stripped[:-1]
                needs_map[current] = []
                collecting = False
            elif current and indent == 4 and stripped.startswith('needs:'):
                val = stripped.partition(':')[2].strip()
                if val.startswith('[') and ']' not in val:
                    collecting = True
                    buf = [val.lstrip('[')]
                elif val.startswith('['):
                    needs_map[current] = [x.strip() for x in val[1:-1].split(',') if x.strip()]
                elif val:
                    needs_map[current] = [val]
            elif current and collecting:
                buf.append(stripped)
                if ']' in stripped:
                    joined = ' '.join(buf).rstrip(']')
                    needs_map[current] = [x.strip() for x in joined.split(',') if x.strip()]
                    collecting = False

        descendants = set()
        frontier = {'images'}
        while frontier:
            nxt = {job for job, deps in needs_map.items() if set(deps) & frontier and job not in descendants}
            descendants |= nxt
            frontier = nxt
        self.assertEqual(
            descendants,
            self.PROFILED_JOBS | {'linux-install', 'apt-install', 'guide-preview',
                                  'release', 'apt-publish', 'guide-deploy'},
        )
        for job in descendants:
            cond = str(jobs[job].get('if', ''))
            self.assertIn('always() && !failure() && !cancelled()', cond, job)
            self.assertNotIn("contains(needs.*.result, 'skipped')", cond, job)
            for dep in needs_map[job]:
                if dep not in ('changes', 'images'):
                    self.assertIn(f"needs.{dep}.result == 'success'", cond, (job, dep))

import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
import guide


def png_bytes(width, height):
    """Minimal PNG header sufficient for png_size() validation."""
    return (b'\x89PNG\r\n\x1a\n'
            + struct.pack('>I', 13) + b'IHDR'
            + struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
            + b'\x00\x00\x00\x00')


class GuideTest(unittest.TestCase):
    def setUp(self):
        self.temporary = TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.site = self.root / 'site'

    def page(self, slug, body=''):
        guide.write(self.site / slug / 'index.html', '<!doctype html><main>' + body + '</main>')

    def minimal_site(self):
        for slug in guide.doc_slugs():
            self.page(slug)
        self.page('third-party', '<h1>Third-party notices</h1>')
        guide.write(self.site / '404.html', '<!doctype html><main><h1>404</h1></main>')
        guide.write(self.site / 'pagefind/pagefind-entry.json', '{}')
        guide.write(self.site / '.nojekyll', '')

    def make_firmware(self, version_str='1.0.0', offset='0x0'):
        firmware = self.root / 'firmware'
        settings = {'flash_mode': 'dio', 'flash_freq': '80m', 'flash_size': '16MB'}
        package = {
            'version': version_str,
            'chip': 'esp32s3',
            'flash_settings': settings,
            'merged': {'offset': offset, 'file': guide.MERGED},
        }
        guide.write(firmware / 'flash_args.json', json.dumps(package))
        (firmware / guide.MERGED).write_bytes(b'firmware fixture')
        return firmware

    def make_screenshots(self, width=1920, height=1080):
        shots = self.root / 'screenshots'
        scenarios = json.loads(guide.read(guide.GUIDE / 'screenshots.json'))
        payload = png_bytes(width, height)
        for scenario in scenarios:
            folder = shots / scenario
            folder.mkdir(parents=True, exist_ok=True)
            (folder / f'{scenario}-light.png').write_bytes(payload)
            (folder / f'{scenario}-dark.png').write_bytes(payload)
        return shots

    def prepare_args(self, **overrides):
        defaults = dict(
            firmware=None,
            screenshots=None,
            release=False,
            apt_url=guide.PAGES_URL,
            fingerprint=None,
        )
        defaults.update(overrides)
        return argparse.Namespace(**defaults)

    def test_doc_slugs_include_home_and_all_new_pages(self):
        slugs = guide.doc_slugs()
        self.assertIn('', slugs)
        self.assertEqual(len(slugs), 49)
        for slug in ('start', 'apt', 'flash', 'pc/config', 'pc/settings', 'pc/servo',
                     'concepts/protocol', 'reference/cli', 'reference/vdev'):
            self.assertIn(slug, slugs)

    def test_protocol_data_emits_modules_enums_and_diagnostics(self):
        data = guide.protocol_data()
        self.assertRegex(data['descriptorHash'], r'^0x[0-9A-F]{8}$')
        types_by_name = {t['type']: t for t in data['types']}
        self.assertIn('actuator.pwm_dir', types_by_name)
        self.assertIn('actuator.servo_pwm', types_by_name)
        pwm = types_by_name['actuator.pwm_dir']
        self.assertTrue(pwm['params'])
        self.assertTrue(pwm['signals'])
        pid = types_by_name['controller.cascade_pid']
        self.assertTrue(pid['inputs'])
        self.assertTrue(pid['actions'])

        results = {r['name']: r['code'] for r in data['results']}
        self.assertEqual(results['Fault'], 9)
        details = {d['name']: d['code'] for d in data['details']}
        self.assertEqual(details['FaultLatched'], 38)

        diag_by_name = {d['name']: d for d in data['diagnostics']}
        self.assertIn('CrcError', diag_by_name)
        self.assertIn('ConfigInvalid', diag_by_name)
        self.assertIn('severity', diag_by_name['CrcError'])
        self.assertIn('blocksArm', diag_by_name['CrcError'])

    def test_prepare_writes_generated_json_and_syncs_vendor_and_notices(self):
        public_dir = self.root / 'public'
        out_json = self.root / 'generated.json'
        written = guide.prepare_astro(self.prepare_args(), public_dir=public_dir, output=out_json)
        self.assertEqual(written, out_json)

        data = json.loads(guide.read(out_json))
        self.assertEqual(data['basePath'], '/drivelink_v2')
        self.assertFalse(data['releaseMode'])
        self.assertTrue(data['fingerprintIsOfficial'])
        self.assertFalse(data['flasher']['available'])
        self.assertEqual(len(data['screenshots']), 15)
        self.assertTrue(all(not s['available'] for s in data['screenshots'].values()))
        self.assertIn('protocol', data)
        self.assertTrue((public_dir / 'esp-web-tools/install-button.js').is_file())
        self.assertTrue((public_dir / 'third-party/index.html').is_file())
        self.assertTrue((public_dir / 'third-party/NOTICES.md').is_file())
        self.assertFalse((public_dir / 'flash').exists())

    def test_asset_links_normalize_tilde_for_github_releases(self):
        self.assertEqual(
            guide.asset_url('drivelink_1.0.0~ubuntu26.04_amd64.deb', '1.0.0'),
            guide.PROJECT + '/releases/download/v1.0.0/drivelink_1.0.0.ubuntu26.04_amd64.deb',
        )
        entries = guide.asset_entries('1.0.0')
        self.assertEqual(entries['gui_amd64']['filename'], 'drivelink_1.0.0~ubuntu26.04_amd64.deb')
        self.assertTrue(entries['gui_amd64']['url'].endswith('/drivelink_1.0.0.ubuntu26.04_amd64.deb'))

    def test_firmware_manifest_staging_and_esptool_share_input(self):
        firmware = self.make_firmware('1.0.0')
        info = guide.firmware_info(firmware, '1.0.0', strict=True)
        public_dir = self.root / 'public'
        flasher = guide.stage_public_firmware(public_dir, firmware, info)
        self.assertTrue(flasher['available'])
        self.assertEqual(flasher['version'], '1.0.0')
        self.assertEqual(flasher['manifestUrl'], '/drivelink_v2/flash/manifest.json')
        self.assertEqual(flasher['scriptUrl'], '/drivelink_v2/esp-web-tools/install-button.js')

        manifest = json.loads(guide.read(public_dir / 'flash/manifest.json'))
        self.assertEqual(manifest['version'], '1.0.0')
        self.assertEqual(manifest['builds'], [
            {'chipFamily': 'ESP32-S3', 'parts': [{'path': guide.MERGED, 'offset': 0}]},
        ])
        self.assertEqual((public_dir / 'flash' / guide.MERGED).read_bytes(), b'firmware fixture')
        self.assertIn('--flash_size 16MB', guide.esptool_command(info))

        # Clearing firmware removes previously staged flash/ directory.
        cleared = guide.stage_public_firmware(public_dir, None, None)
        self.assertFalse(cleared['available'])
        self.assertFalse((public_dir / 'flash').exists())

        with self.assertRaisesRegex(guide.GuideError, 'does not match'):
            guide.firmware_info(firmware, '2.0.0', strict=True)

        bad_fw = self.make_firmware('1.0.0', offset='0x20000')
        with self.assertRaisesRegex(guide.GuideError, 'offset 0'):
            guide.firmware_info(bad_fw, '1.0.0', strict=True)

    def test_strict_release_validation_and_screenshot_staging(self):
        public_dir = self.root / 'public'
        out_json = self.root / 'generated.json'

        with self.assertRaisesRegex(guide.GuideError, 'firmware package'):
            guide.firmware_info(None, '1.0.0', strict=True)
        with self.assertRaisesRegex(guide.GuideError, 'guide screenshots'):
            guide.stage_public_screenshots(public_dir, None, strict=True)
        with self.assertRaisesRegex(guide.GuideError, 'public apt URL'):
            guide.prepare_astro(
                self.prepare_args(release=True, apt_url='http://localhost:8000/drivelink_v2'),
                public_dir=public_dir, output=out_json,
            )
        with self.assertRaisesRegex(guide.GuideError, 'committed apt fingerprint'):
            guide.prepare_astro(
                self.prepare_args(release=True, fingerprint='0' * 40),
                public_dir=public_dir, output=out_json,
            )

        bad_shots = self.make_screenshots(width=800, height=600)
        with self.assertRaisesRegex(guide.GuideError, '1920×1080'):
            guide.stage_public_screenshots(public_dir, bad_shots, strict=True)

        release_ver = guide.version.base()
        firmware = self.make_firmware(release_ver)
        shots = self.make_screenshots(1920, 1080)
        guide.prepare_astro(
            self.prepare_args(release=True, firmware=firmware, screenshots=shots),
            public_dir=public_dir, output=out_json,
        )
        data = json.loads(guide.read(out_json))
        self.assertTrue(data['releaseMode'])
        self.assertTrue(data['flasher']['available'])
        self.assertTrue(all(s['available'] for s in data['screenshots'].values()))
        self.assertTrue((public_dir / 'images/screenshots/connect-light.png').is_file())
        self.assertTrue((public_dir / 'images/screenshots/connect-dark.png').is_file())

    def test_unknown_page_missing_search_and_nojekyll_fail(self):
        self.minimal_site()
        guide.check_site(self.site)

        self.page('unlisted')
        with self.assertRaisesRegex(guide.GuideError, 'disagree'):
            guide.check_site(self.site)
        (self.site / 'unlisted/index.html').unlink()
        (self.site / 'unlisted').rmdir()

        (self.site / 'pagefind/pagefind-entry.json').unlink()
        with self.assertRaisesRegex(guide.GuideError, 'search index'):
            guide.check_site(self.site)
        guide.write(self.site / 'pagefind/pagefind-entry.json', '{}')

        (self.site / '.nojekyll').unlink()
        with self.assertRaisesRegex(guide.GuideError, r'\.nojekyll'):
            guide.check_site(self.site)

    def test_checks_links_anchors_alt_assets_and_duplicate_svg_defs_ids(self):
        self.minimal_site()
        self.page('downloads', '<h1 id="files">Files</h1>')
        guide.write(
            self.site / '_astro/app.css',
            '.ok{background:url("data:image/svg+xml;base64,AAAA");}',
        )
        self.page(
            '',
            '<link rel="canonical" href="https://drivelinkorg.github.io/drivelink_v2/">'
            '<link rel="stylesheet" href="/drivelink_v2/_astro/app.css">'
            '<a href="/drivelink_v2/downloads/#files">Valid</a>'
            '<a href="https://example.com/">External link</a>'
            '<svg><defs><marker id="paths-arrow"></marker><pattern id="paths-dots"></pattern></defs></svg>',
        )
        guide.check_site(self.site)

        # Colliding SVG <defs> IDs across two inline diagrams on the same page must fail.
        self.page(
            'pc/wire',
            '<svg><defs><marker id="shared-arrow"></marker></defs></svg>'
            '<svg><defs><marker id="shared-arrow"></marker></defs></svg>',
        )
        with self.assertRaisesRegex(guide.GuideError, 'duplicate id shared-arrow'):
            guide.check_site(self.site)
        self.page('pc/wire', '')

        # Broken anchor, missing target, out-of-mount link, missing alt, external assets, bad CSS url.
        self.page(
            '',
            '<a href="/drivelink_v2/downloads/#typo">Wrong anchor</a>'
            '<a href="/drivelink_v2/invalid/">Wrong path</a>'
            '<a href="/downloads/">Outside mount</a>'
            '<script src="//example.com/code.js"></script>'
            '<img src="https://example.com/photo.png">'
            '<iframe src="/drivelink_v2/downloads/"></iframe>',
        )
        guide.write(self.site / '_astro/bad.css', '@import "https://cdn.example.com/font.css";')
        with self.assertRaises(guide.GuideError) as problem:
            guide.check_site(self.site)
        for message in ('missing anchor', 'missing target', 'leaves the site mount',
                        'missing alt', 'external or unsupported asset', 'unsupported tag <iframe>'):
            self.assertIn(message, str(problem.exception))

    def test_combining_preserves_every_apt_file_sha256(self):
        self.minimal_site()
        apt = self.root / 'apt'
        guide.write(apt / 'dists/noble/InRelease', 'signed index')
        guide.write(apt / 'pool/main/d/drive/drive.deb', 'example package')
        guide.write(apt / guide.KEY, 'key')
        guide.write(apt / 'index.html', 'old landing page')
        out = self.root / 'combined'

        guide.combine(self.site, apt, out)
        self.assertEqual(guide.apt_snapshot(apt), guide.apt_snapshot(out))
        self.assertEqual(guide.read(out / 'index.html'), guide.read(self.site / 'index.html'))
        self.assertTrue((out / '.nojekyll').is_file())

        # Standalone check rejects protected apt paths; allow_apt permits combined output.
        with self.assertRaisesRegex(guide.GuideError, 'protected apt path'):
            guide.check_site(out, allow_apt=False)
        guide.check_site(out, allow_apt=True)

        # Colliding apt path in guide site is refused.
        guide.write(self.site / guide.KEY, 'collision')
        with self.assertRaisesRegex(guide.GuideError, 'protected apt path'):
            guide.combine(self.site, apt, self.root / 'another')

    def test_from_published_reuses_screenshots_and_flasher(self):
        published = self.root / 'gh-pages'
        payload = png_bytes(1920, 1080)
        # Legacy assets/screenshots layout (partial: only two scenarios present)
        for scenario in ('connect', 'device'):
            guide.write(published / f'assets/screenshots/{scenario}-light.png', '')
            (published / f'assets/screenshots/{scenario}-light.png').write_bytes(payload)
            (published / f'assets/screenshots/{scenario}-dark.png').write_bytes(payload)
        manifest = {
            'name': 'DriveLink',
            'version': '0.3.1',
            'new_install_prompt_erase': False,
            'builds': [{'chipFamily': 'ESP32-S3', 'parts': [{'path': guide.MERGED, 'offset': 0}]}],
        }
        guide.write(published / 'flash/manifest.json', json.dumps(manifest))
        (published / 'flash' / guide.MERGED).write_bytes(b'published merged bin')

        public_dir = self.root / 'public-legacy'
        out_json = self.root / 'generated-legacy.json'
        guide.prepare_astro(
            self.prepare_args(from_published=published),
            public_dir=public_dir, output=out_json,
        )
        data = json.loads(guide.read(out_json))
        self.assertTrue(data['flasher']['available'])
        self.assertEqual(data['flasher']['version'], '0.3.1')
        self.assertEqual((public_dir / 'flash' / guide.MERGED).read_bytes(), b'published merged bin')
        self.assertTrue(data['screenshots']['connect']['available'])
        self.assertTrue(data['screenshots']['device']['available'])
        self.assertFalse(data['screenshots']['device-settings']['available'])
        self.assertTrue((public_dir / 'images/screenshots/connect-light.png').is_file())
        self.assertTrue((public_dir / 'images/screenshots/connect-dark.png').is_file())

        # Astro images/screenshots takes precedence over legacy assets/screenshots.
        (published / 'images/screenshots').mkdir(parents=True, exist_ok=True)
        (published / 'images/screenshots/device-settings-light.png').write_bytes(payload)
        (published / 'images/screenshots/device-settings-dark.png').write_bytes(payload)
        public_astro = self.root / 'public-astro'
        out_astro = self.root / 'generated-astro.json'
        guide.prepare_astro(
            self.prepare_args(from_published=published),
            public_dir=public_astro, output=out_astro,
        )
        data_astro = json.loads(guide.read(out_astro))
        self.assertTrue(data_astro['screenshots']['device-settings']['available'])
        self.assertFalse(data_astro['screenshots']['connect']['available'])

        # Release builds must not reuse published assets.
        with self.assertRaisesRegex(guide.GuideError, 'cannot reuse published assets'):
            guide.prepare_astro(
                self.prepare_args(release=True, from_published=published),
                public_dir=self.root / 'public-rel', output=self.root / 'generated-rel.json',
            )

    def test_lightbox_dialog_shell_passes_site_check(self):
        self.minimal_site()
        self.page(
            'pc/wire',
            '<figure class="dl-diagram not-content">'
            '<svg viewBox="0 0 780 380"><defs><marker id="bw-arr"></marker></defs></svg>'
            '<figcaption class="dl-diagram__caption"><strong>Wiring.</strong></figcaption>'
            '</figure>'
            '<dialog class="dl-lightbox not-content" aria-modal="true" aria-label="Enlarged figure">'
            '<button type="button" class="dl-lightbox__close" aria-label="Close enlarged figure">'
            '<svg viewBox="0 0 20 20" aria-hidden="true"><path d="M5 5l10 10M15 5L5 15"></path></svg>'
            '</button>'
            '<div class="dl-lightbox__stage"><div class="dl-lightbox__media"></div></div>'
            '<div class="dl-lightbox__caption" hidden></div>'
            '</dialog>',
        )
        guide.check_site(self.site)

    def test_figure_lightbox_core_unit_tests(self):
        node = shutil.which('node')
        if not node:
            self.skipTest('node is not installed on PATH')
        result = subprocess.run(
            [node, '--experimental-strip-types', '--test', str(guide.GUIDE / 'tests/figure-lightbox.test.mjs')],
            cwd=guide.GUIDE,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()

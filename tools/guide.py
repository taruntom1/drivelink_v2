#!/usr/bin/env python3
"""Prepare, build, check, serve or combine the Astro DriveLink guide with the signed apt tree."""
from __future__ import annotations

import argparse
import hashlib
import html
from html.parser import HTMLParser
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import quote, unquote, urljoin, urlsplit

import version


ROOT = Path(__file__).resolve().parents[1]
GUIDE = ROOT / 'guide'
OUT = ROOT / 'build/guide'
PROJECT = 'https://github.com/drivelinkorg/drivelink_v2'
BASE = '/drivelink_v2/'
PAGES_URL = 'https://drivelinkorg.github.io' + BASE.rstrip('/')
KEY = 'drivelink-archive-keyring.asc'
FINGERPRINT = ROOT / 'packaging/apt/FINGERPRINT'
APT_PATHS = {'dists', 'pool', KEY}
MERGED = 'drivelink-merged.bin'
FIGURES = {
    'connect': ('The Connect page has separate Serial and Agent tabs.',
                'Connect to your controller with the DriveLink desktop app.'),
    'device': ('The Device page lists the controller status and firmware version.',
               'See the controller’s status and firmware version in the app.'),
    'device-settings': ('Device settings lists the limits with a pending limits.loops change, Current 4 to Pending 6, after reboot.',
                        'A staged capacity limit waits for Save and reboot. The Limits card still shows the running value.'),
    'layout-add-instance': ('The Add instance dialog lists module types and their compatible loops.',
                            'Choose a module type and the loop it will run on.'),
    'layout-review': ('The Layout review lists staged changes with their old and new values.',
                      'Review pending changes before saving and rebooting.'),
    'monitor-command-disarmed': ('The Manual command card shows duty_sp and velocity_sp while disarmed.',
                                 'Set up the duty input while disarmed. The example uses a simulated drive.'),
    'monitor': ('The Monitor plots show live traces beside the signal list and Manual command card.',
                'Monitor plots and manual commands on a simulated drive.'),
    'tune': ('The Tune page shows step traces with the target and measured velocity.',
             'Compare step runs on the same plot.'),
    'tune-identify': ('Plant identification shows a fitted response and suggested PI gains.',
                      'A simulated response and its fit. Use the duty you verified on your own bench.'),
    'layout-calibration-applied': ('The Calibration tab shows four levels at 3 and the sensor orientation.',
                                   'A simulated IMU with four calibration levels at 3.'),
    'update-confirmed': ('The firmware update dialog shows Confirmed after reconnecting.',
                         'The example virtual device has booted and confirmed its new image.'),
    'remote-agent-found': ('The Agent tab lists an agent found on the local network.',
                           'Select a discovered agent to fill in its address.'),
    'remote-agent': ('The Agent tab lists the available devices and their connection state.',
                     'Choose an online device from the agent’s list.'),
    'remote-monitor-observer': ('Monitor shows live data while ROS holds the control lease.',
                                'You can watch the device while another client controls it.'),
    'remote-take-ros': ('The Take lease confirmation identifies ROS as the current holder.',
                        'A takeover stops the current holder. Confirm only when it is safe to stop.'),
}


class GuideError(ValueError):
    pass


def read(path):
    return path.read_text(encoding='utf-8')


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8', newline='\n')


def doc_slugs(docs_dir=None):
    """Return the sorted URL slugs derived from Astro content docs under guide/src/content/docs."""
    root = Path(docs_dir) if docs_dir is not None else GUIDE / 'src/content/docs'
    if not root.is_dir():
        raise GuideError(f'docs directory is missing: {root}')
    slugs = []
    for path in sorted(root.rglob('*')):
        if not path.is_file() or path.suffix.lower() not in {'.md', '.mdx'}:
            continue
        rel = path.relative_to(root).with_suffix('').as_posix()
        if rel == 'index':
            slug = ''
        elif rel.endswith('/index'):
            slug = rel[:-len('/index')]
        else:
            slug = rel
        slugs.append(slug)
    if slugs.count('') != 1 or len(set(slugs)) != len(slugs):
        raise GuideError('guide content must have one home page and unique paths')
    if any(slug and not re.fullmatch(r'[a-z0-9]+(?:[-/][a-z0-9]+)*', slug) for slug in slugs):
        raise GuideError('guide content contains an invalid page path')
    return sorted(slugs)


def fingerprint(text):
    value = ''.join(text.split()).upper()
    if not re.fullmatch(r'[0-9A-F]{40}', value):
        raise GuideError('apt fingerprint must contain 40 hexadecimal digits')
    return ' '.join(value[index:index+4] for index in range(0, len(value), 4))


def asset_url(name, release):
    # GitHub Release normalizes the tilde in Debian asset names to a dot.
    # SHA256SUMS and the apt pool use the original name.
    return f'{PROJECT}/releases/download/v{release}/{quote(name.replace("~", "."))}'


def asset_entries(release):
    names = {
        'windows': (f'DriveLink-{release}-setup.exe', 'Download the Windows installer'),
        'gui_amd64': (f'drivelink_{release}~ubuntu26.04_amd64.deb', 'Download the amd64 package'),
        'gui_arm64': (f'drivelink_{release}~ubuntu26.04_arm64.deb', 'Download the arm64 package'),
        'cli_amd64': (f'drivelink-cli_{release}~ubuntu26.04_amd64.deb', 'Download the amd64 dependency'),
        'cli_arm64': (f'drivelink-cli_{release}~ubuntu26.04_arm64.deb', 'Download the arm64 dependency'),
        'firmware': (f'drivelink-firmware-{release}.zip', 'Download the firmware zip'),
        'checksums': ('SHA256SUMS', 'Download SHA256SUMS'),
    }
    return {
        key: {'filename': name, 'label': label, 'url': asset_url(name, release)}
        for key, (name, label) in names.items()
    }


def firmware_info(folder, release, strict):
    if folder is None:
        if strict:
            raise GuideError('a release build needs the firmware package')
        return None
    info = json.loads(read(folder / 'flash_args.json'))
    settings = info['flash_settings']
    package_version = info['version']
    if package_version != release and (strict or not package_version.startswith(release + '+g')):
        raise GuideError(f'firmware version {package_version} does not match {release}')
    if (info['chip'] != 'esp32s3' or info['merged'] != {'offset': '0x0', 'file': MERGED}
            or not (folder / MERGED).is_file() or (folder / MERGED).stat().st_size == 0):
        raise GuideError('the firmware package needs a merged ESP32-S3 image at offset 0')
    for key, permitted in [('flash_mode', r'qio|qout|dio|dout'),
                           ('flash_size', r'16MB'), ('flash_freq', r'(20|26|40|80)m')]:
        if not re.fullmatch(permitted, settings[key]):
            raise GuideError(f'unexpected firmware setting {key}: {settings[key]}')
    return info


def esptool_command(info):
    settings = info['flash_settings'] if info else {
        'flash_mode': 'dio', 'flash_size': '16MB', 'flash_freq': '80m',
    }
    flags = ' '.join(f'--{key} {settings[key]}' for key in ('flash_mode', 'flash_size', 'flash_freq'))
    return f'-m esptool --chip esp32s3 -p PORT -b 921600 write_flash {flags} 0x0 {MERGED}'


def png_size(path):
    with path.open('rb') as stream:
        header = stream.read(24)
    if header[:16] != b'\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR':
        raise GuideError(f'not a PNG: {path}')
    return int.from_bytes(header[16:20], 'big'), int.from_bytes(header[20:24], 'big')


def load_protocol_defs():
    sys.path.insert(0, str(ROOT / 'tools/gen'))
    try:
        import descriptor_hash
        import emit_docs
        import model
    finally:
        sys.path.pop(0)
    try:
        defs = model.load_defs(ROOT / 'protocol/defs')
    except model.SpecError as exc:
        raise GuideError(f'protocol reference: {exc}') from exc
    return defs, descriptor_hash.descriptor_hash(defs), emit_docs


def protocol_data():
    defs, hash_value, emit_docs = load_protocol_defs()
    reg = defs['registry']
    source_ids = {s['name']: s['id'] for s in defs['diag']['sources']}

    types = []
    for spec in defs['types']:
        live = [i for i in spec['items'] if not i['retired']]
        retired = [
            {'id': i['id'], 'idHex': f"0x{i['id']:04X}", 'name': i['name']}
            for i in spec['items'] if i['retired']
        ]

        def serialize_items(kind):
            rows = []
            for item in live:
                if item['kind'] != kind:
                    continue
                vtype = item['type']
                if item['values']:
                    vtype = 'enum (' + ', '.join(f"{v['name']}={v['value']}" for v in item['values']) + ')'
                flags = list(item['flags'])
                if item['ref']:
                    flags.append(f"ref:{item['ref']}")
                rows.append({
                    'id': item['id'],
                    'idHex': f"0x{item['id']:04X}",
                    'name': item['name'],
                    'type': item['type'],
                    'typeDisplay': vtype,
                    'unit': item['unit'],
                    'range': emit_docs.range_text(item),
                    'default': emit_docs.value_text(item, 'default'),
                    'flags': flags,
                    'ref': item['ref'],
                    'values': item['values'],
                    'description': item['description'],
                })
            return rows

        actions = [
            {
                'id': item['id'],
                'idHex': f"0x{item['id']:04X}",
                'name': item['name'],
                'runsIn': item['runs_in'],
                'args': item['args'],
                'argsDisplay': emit_docs.arg_list(item['args']),
                'results': item['results'],
                'resultsDisplay': emit_docs.arg_list(item['results']),
                'blob': item['blob'],
                'description': item['description'],
            }
            for item in live if item['kind'] == 'action'
        ]

        types.append({
            'type': spec['type'],
            'ns': spec['ns'],
            'typeId': spec['type_id'],
            'typeIdHex': f"0x{spec['type_id']:02X}",
            'loops': spec['loops'],
            'description': spec['description'],
            'params': serialize_items('param'),
            'signals': serialize_items('signal'),
            'inputs': serialize_items('input'),
            'actions': actions,
            'retired': retired,
        })

    enums = reg['wire_enums']
    results = [{'code': value, 'name': name} for name, value in enums['Result'].items()]
    details = [{'code': value, 'name': name} for name, value in enums['Detail'].items()]
    diagnostics = [
        {
            'source': c['source'],
            'sourceId': source_ids[c['source']],
            'sourceIdHex': f"0x{source_ids[c['source']]:02X}",
            'code': c['code'],
            'codeHex': f"0x{c['code']:04X}",
            'name': c['name'],
            'severity': c['severity'],
            'kind': c['kind'],
            'clears': c['clears'],
            'blocksArm': c['blocks_arm'],
            'disarms': c['disarms'],
            'retired': c['retired'],
            'arg0': '-' if c['arg0'] is None else c['arg0'],
            'arg1': '-' if c['arg1'] is None else c['arg1'],
            'description': c['description'],
        }
        for c in defs['diag']['codes']
    ]
    msg_types = [
        {
            'value': m['value'],
            'valueHex': f"0x{m['value']:02X}",
            'name': m['name'],
            'class': m['class'],
            'direction': emit_docs.DIRECTION_TEXT[m['direction']],
            'description': m['description'],
        }
        for m in reg['msg_types']
    ]
    channel_ranges = [
        {
            'name': r['name'],
            'symbol': r['symbol'],
            'first': r['first'],
            'firstHex': f"0x{r['first']:02X}",
            'last': r['last'],
            'lastHex': f"0x{r['last']:02X}",
            'usableCount': r['usable_count'],
            'direction': emit_docs.DIRECTION_TEXT[r['direction']],
            'description': r['description'],
        }
        for r in reg['channel_ranges']
    ]
    return {
        'descriptorHash': f'0x{hash_value:08X}',
        'systemTypeId': f"0x{reg['system_type_id']:02X}",
        'loopTypeId': f"0x{reg['loop_type_id']:02X}",
        'msgTypes': msg_types,
        'channelRanges': channel_ranges,
        'results': results,
        'details': details,
        'diagnostics': diagnostics,
        'types': types,
    }


def sync_public_vendor(public_dir):
    """Sync local esp-web-tools scripts and third-party license notices into guide/public."""
    resources = ROOT / 'host/gui/resources'
    vendor = GUIDE / 'vendor/esp-web-tools'

    esp_dst = public_dir / 'esp-web-tools'
    if esp_dst.exists():
        shutil.rmtree(esp_dst)
    esp_dst.mkdir(parents=True, exist_ok=True)
    for path in sorted(vendor.glob('*.js')):
        shutil.copyfile(path, esp_dst / path.name)

    notices = public_dir / 'third-party'
    if notices.exists():
        shutil.rmtree(notices)
    notices.mkdir(parents=True, exist_ok=True)
    for source, name in [
        (resources / 'fonts/Inter-OFL.txt', 'Inter-OFL.txt'),
        (resources / 'fonts/JetBrainsMono-OFL.txt', 'JetBrainsMono-OFL.txt'),
        (resources / 'icons/LICENSE', 'Lucide-LICENSE.txt'),
        (vendor / 'LICENSE', 'ESP-Web-Tools-LICENSE.txt'),
        (GUIDE / 'vendor/NOTICES.md', 'NOTICES.md'),
    ]:
        shutil.copyfile(source, notices / name)
    for license_file in sorted((GUIDE / 'vendor/licenses').glob('*.txt')):
        shutil.copyfile(license_file, notices / license_file.name)
    links = ''.join(f'<li><a href="{quote(file.name)}">{html.escape(file.name)}</a></li>'
                    for file in sorted(notices.iterdir()))
    write(notices / 'index.html',
          '<!doctype html><html lang="en"><meta charset="utf-8"><title>Third-party notices</title>'
          f'<body><main><h1>Third-party notices</h1><ul>{links}</ul></main></body></html>\n')


def published_firmware_info(published):
    """Read a previously published flash/manifest.json + merged image from a gh-pages snapshot."""
    flash_dir = Path(published) / 'flash'
    manifest_path = flash_dir / 'manifest.json'
    merged_path = flash_dir / MERGED
    if not manifest_path.is_file() or not merged_path.is_file() or merged_path.stat().st_size == 0:
        return None, None
    try:
        manifest = json.loads(read(manifest_path))
    except (OSError, json.JSONDecodeError) as exc:
        raise GuideError(f'invalid published flash manifest: {exc}') from exc
    ver = manifest.get('version')
    expected_builds = [{'chipFamily': 'ESP32-S3', 'parts': [{'path': MERGED, 'offset': 0}]}]
    if not isinstance(ver, str) or not ver.strip() or manifest.get('builds') != expected_builds:
        raise GuideError('published flash manifest does not match expected ESP32-S3 merged layout')
    return flash_dir, {'version': ver.strip(), 'flash_settings': None}


def stage_public_firmware(public_dir, folder, info):
    """Stage or clear guide/public/flash/ for Astro's WebFlasher component."""
    flash_dir = public_dir / 'flash'
    if flash_dir.exists():
        shutil.rmtree(flash_dir)
    if info is None:
        return {
            'available': False,
            'version': None,
            'manifestUrl': f'{BASE}flash/manifest.json',
            'scriptUrl': f'{BASE}esp-web-tools/install-button.js',
        }
    flash_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(folder / MERGED, flash_dir / MERGED)
    manifest = {
        'name': 'DriveLink',
        'version': info['version'],
        'new_install_prompt_erase': False,
        'builds': [{'chipFamily': 'ESP32-S3', 'parts': [{'path': MERGED, 'offset': 0}]}],
    }
    write(flash_dir / 'manifest.json', json.dumps(manifest, indent=2) + '\n')
    return {
        'available': True,
        'version': info['version'],
        'manifestUrl': f'{BASE}flash/manifest.json',
        'scriptUrl': f'{BASE}esp-web-tools/install-button.js',
    }


def published_screenshots_dir(published):
    """Locate a published screenshot directory (Astro images/screenshots or legacy assets/screenshots)."""
    root = Path(published)
    for rel in ('images/screenshots', 'assets/screenshots'):
        candidate = root / rel
        if candidate.is_dir():
            return candidate
    return None


def stage_public_screenshots(public_dir, shots, strict, published=None):
    """Validate and stage light/dark 1920x1080 GUI screenshots into guide/public/images/screenshots/."""
    scenarios = json.loads(read(GUIDE / 'screenshots.json'))
    if set(scenarios) != set(FIGURES) or len(scenarios) != len(FIGURES):
        raise GuideError('each listed screenshot needs one guide figure')

    target_dir = public_dir / 'images/screenshots'
    if target_dir.exists():
        shutil.rmtree(target_dir)

    if shots is None and strict:
        raise GuideError('a release build needs the guide screenshots')

    published_dir = published_screenshots_dir(published) if shots is None and published is not None else None

    entries = {}
    for scenario in scenarios:
        alt, caption = FIGURES[scenario]
        light_name = f'{scenario}-light.png'
        dark_name = f'{scenario}-dark.png'
        available = False
        if shots is not None:
            target_dir.mkdir(parents=True, exist_ok=True)
            for theme, filename in (('light', light_name), ('dark', dark_name)):
                items = [path for path in (shots / scenario).glob('*.png')
                         if theme in path.stem.lower() and png_size(path) == (1920, 1080)]
                if len(items) != 1:
                    raise GuideError(f'{scenario} needs exactly one {theme} 1920×1080 screenshot')
                shutil.copyfile(items[0], target_dir / filename)
            available = True
        elif published_dir is not None:
            light_src = published_dir / light_name
            dark_src = published_dir / dark_name
            if (light_src.is_file() and dark_src.is_file()
                    and png_size(light_src) == (1920, 1080)
                    and png_size(dark_src) == (1920, 1080)):
                target_dir.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(light_src, target_dir / light_name)
                shutil.copyfile(dark_src, target_dir / dark_name)
                available = True
        entries[scenario] = {
            'alt': alt,
            'caption': caption,
            'available': available,
            'lightUrl': f'{BASE}images/screenshots/{light_name}',
            'darkUrl': f'{BASE}images/screenshots/{dark_name}',
        }
    return entries


def prepare_astro(args, *, public_dir=None, output=None):
    """Generate guide/src/data/generated.json and sync static vendor/firmware/screenshot inputs."""
    release = version.base()
    published = getattr(args, 'from_published', None)
    if args.release and published is not None:
        raise GuideError('release builds cannot reuse published assets')

    apt_url = args.apt_url.rstrip('/')
    if args.release and apt_url != PAGES_URL:
        raise GuideError('release builds must use the public apt URL')
    if not re.fullmatch(r'(?:https://[A-Za-z0-9_./:-]+|http://localhost(?::\d+)?/[A-Za-z0-9_./-]+)', apt_url):
        raise GuideError('apt URL must use HTTPS or http://localhost')

    public_fingerprint = fingerprint(read(FINGERPRINT))
    key_fingerprint = fingerprint(args.fingerprint or public_fingerprint)
    if args.release and key_fingerprint != public_fingerprint:
        raise GuideError('release builds must use the committed apt fingerprint')

    firmware_dir = args.firmware
    info = firmware_info(firmware_dir, release, args.release)
    if info is None and published is not None:
        firmware_dir, info = published_firmware_info(published)
    settings = (info['flash_settings'] if info and info.get('flash_settings') else {
        'flash_mode': 'dio', 'flash_size': '16MB', 'flash_freq': '80m',
    })

    target_public = Path(public_dir) if public_dir is not None else GUIDE / 'public'
    sync_public_vendor(target_public)
    flasher = stage_public_firmware(target_public, firmware_dir, info)
    screenshots = stage_public_screenshots(target_public, args.screenshots, args.release, published=published)

    data = {
        'version': release,
        'releaseMode': bool(args.release),
        'projectUrl': PROJECT,
        'releaseUrl': f'{PROJECT}/releases/tag/v{release}',
        'basePath': BASE.rstrip('/'),
        'aptUrl': apt_url,
        'fingerprint': key_fingerprint,
        'fingerprintIsOfficial': key_fingerprint == public_fingerprint,
        'fingerprintUrl': f'{PROJECT}/blob/v{release}/packaging/apt/FINGERPRINT',
        'assets': asset_entries(release),
        'esptool': {
            'command': esptool_command(info if info and info.get('flash_settings') else None),
            'flashMode': settings['flash_mode'],
            'flashSize': settings['flash_size'],
            'flashFreq': settings['flash_freq'],
            'mergedFile': MERGED,
        },
        'flasher': flasher,
        'screenshots': screenshots,
        'protocol': protocol_data(),
    }
    target_output = Path(output) if output is not None else GUIDE / 'src/data/generated.json'
    write(target_output, json.dumps(data, indent=2, ensure_ascii=False) + '\n')
    return target_output


def build_site(out, args):
    """Run prepare, build Astro + Starlight into guide/dist, stage atomically to out, and check."""
    prepare_astro(args)
    npm = shutil.which('npm')
    if not npm:
        raise GuideError('npm is not on PATH; install Node.js 22 to build the guide')
    if not (GUIDE / 'node_modules').is_dir():
        raise GuideError('guide dependencies are not installed; run: npm --prefix guide ci')

    env = dict(os.environ, ASTRO_TELEMETRY_DISABLED='1')
    subprocess.run([npm, 'run', 'build'], cwd=GUIDE, env=env, check=True)

    dist = (GUIDE / 'dist').resolve()
    if not dist.is_dir():
        raise GuideError(f'Astro build did not produce {dist}')

    target = Path(out).resolve()
    if target == dist:
        check_site(dist)
        return dist

    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='guide-', dir=target.parent) as staging:
        ready = Path(staging) / 'site'
        shutil.copytree(dist, ready)
        check_site(ready)
        if target.is_symlink():
            raise GuideError(f'refusing symlink at {target}')
        if target.exists():
            if not (target / 'pagefind/pagefind-entry.json').is_file():
                raise GuideError(f'refusing to replace non-guide directory {target}')
            shutil.rmtree(target)
        ready.rename(target)
    return target


class Page(HTMLParser):
    def __init__(self, path):
        super().__init__(convert_charrefs=True)
        self.ids = set()
        self.links = []
        self.problems = []
        self.feed(read(path))
        self.close()

    def handle_starttag(self, tag, attributes):
        attr = dict(attributes)
        if 'id' in attr:
            ident = attr['id']
            if ident in self.ids:
                self.problems.append(f'duplicate id {ident}')
            self.ids.add(ident)
        if tag == 'img' and attr.get('alt') is None:
            self.problems.append('image is missing alt text')
        if tag in {'base', 'iframe', 'object', 'embed'}:
            self.problems.append(f'unsupported tag <{tag}>')
        if tag == 'a' and attr.get('href'):
            self.links.append((attr['href'], False))
        if tag == 'link' and attr.get('href'):
            rel = {token.lower() for token in (attr.get('rel') or '').split()}
            if 'canonical' in rel:
                if not attr['href'].startswith(PAGES_URL):
                    self.problems.append(f'unexpected canonical link {attr["href"]}')
            else:
                self.links.append((attr['href'], True))
        for name in ('src', 'manifest', 'poster'):
            if attr.get(name):
                self.links.append((attr[name], True))
        if tag == 'pagefind-config' and attr.get('bundle-path'):
            self.links.append((urljoin(attr['bundle-path'], 'pagefind-entry.json'), True))
        for part in (attr.get('srcset') or '').split(','):
            if part.strip():
                self.links.append((part.split()[0], True))


def check_site(out, *, allow_apt=False, expected_slugs=None):
    out = Path(out).resolve()
    if not (out / '.nojekyll').is_file():
        raise GuideError('.nojekyll is missing from built guide')
    if not (out / 'pagefind/pagefind-entry.json').is_file():
        raise GuideError('Pagefind search index is missing')
    if not allow_apt and ({item.name for item in out.iterdir()} & APT_PATHS):
        raise GuideError('guide output collides with protected apt path')

    slugs = doc_slugs() if expected_slugs is None else list(expected_slugs)
    expected = {out / slug / 'index.html' for slug in slugs}
    ignored_roots = {'pagefind', 'third-party', *APT_PATHS}
    not_found = out / '404.html'
    actual = {path for path in out.rglob('*.html')
              if path.relative_to(out).parts[0] not in ignored_roots and path != not_found}
    if actual != expected:
        missing = sorted(p.relative_to(out).as_posix() for p in expected - actual)
        extra = sorted(p.relative_to(out).as_posix() for p in actual - expected)
        detail = []
        if missing:
            detail.append('missing: ' + ', '.join(missing[:10]))
        if extra:
            detail.append('unexpected: ' + ', '.join(extra[:10]))
        raise GuideError('built pages and docs content disagree (' + '; '.join(detail) + ')')

    third_party = out / 'third-party/index.html'
    if not third_party.is_file():
        raise GuideError('third-party notices index is missing')

    html_files = [*expected, third_party]
    if not_found.is_file():
        html_files.append(not_found)
    checked = {path: Page(path) for path in html_files}
    problems = []

    def check_link(source, link, local_only):
        split = urlsplit(link)
        if split.scheme == 'data':
            return
        if split.scheme or split.netloc:
            if local_only or split.scheme not in {'https', 'http', 'mailto'}:
                problems.append(f'{source}: external or unsupported asset {link}')
            return
        rooted = urlsplit(urljoin(BASE + source.relative_to(out).as_posix(), link))
        if not rooted.path.startswith(BASE):
            problems.append(f'{source}: link leaves the site mount {link}')
            return
        target = (out / unquote(rooted.path[len(BASE):])).resolve()
        if not target.is_relative_to(out):
            problems.append(f'{source}: link escapes the site {link}')
            return
        if target.is_dir():
            target /= 'index.html'
        if not target.is_file():
            problems.append(f'{source}: missing target {link}')
        elif rooted.fragment and target in checked and unquote(rooted.fragment) not in checked[target].ids:
            problems.append(f'{source}: missing anchor {link}')

    for source, page in checked.items():
        problems.extend(f'{source}: {problem}' for problem in page.problems)
        for link, local_only in page.links:
            check_link(source, link, local_only)

    css_links = re.compile(r"""url\(\s*['"]?([^'"()\s]+)['"]?\s*\)|@import\s+['"]([^'"]+)['"]""")
    astro_assets = out / '_astro'
    if astro_assets.is_dir():
        for css in sorted(astro_assets.rglob('*.css')):
            for first, second in css_links.findall(read(css)):
                check_link(css, first or second, True)

    manifest = out / 'flash/manifest.json'
    if manifest.is_file():
        for build in json.loads(read(manifest))['builds']:
            for part in build['parts']:
                check_link(manifest, part['path'], True)

    if problems:
        raise GuideError('\n'.join(problems))


def apt_snapshot(root):
    root = Path(root)
    for folder in ('dists', 'pool'):
        if not (root / folder).is_dir():
            raise GuideError(f'apt tree is missing {folder}')
    if not (root / KEY).is_file():
        raise GuideError(f'apt tree is missing {KEY}')
    protected = [root / KEY, *(root / 'dists').rglob('*'), *(root / 'pool').rglob('*')]
    snapshot = {}
    for file in protected:
        if file.is_file():
            with file.open('rb') as stream:
                snapshot[file.relative_to(root)] = hashlib.file_digest(stream, 'sha256').hexdigest()
    return snapshot


def combine(site, apt, out):
    site = Path(site).resolve()
    apt = Path(apt).resolve()
    out = Path(out).resolve()
    if {item.name for item in site.iterdir()} & APT_PATHS:
        raise GuideError('the guide would overwrite a protected apt path')
    check_site(site, allow_apt=False)
    if not {item.name for item in apt.iterdir()} <= {*APT_PATHS, 'index.html', '.nojekyll'}:
        raise GuideError('apt tree has an unexpected root path')
    if out.exists():
        raise GuideError(f'combined output already exists: {out}')
    snapshot = apt_snapshot(apt)
    shutil.copytree(apt, out)
    shutil.copytree(site, out, dirs_exist_ok=True)
    if apt_snapshot(out) != snapshot or not (out / '.nojekyll').is_file():
        raise GuideError('combined site changed the protected apt files')
    check_site(out, allow_apt=True)


def serve(out, port):
    out = Path(out).resolve()
    check_site(out, allow_apt=True)

    class MountedGuide(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=out, **kwargs)

        def send_head(self):
            path = urlsplit(self.path).path
            if path in {'/', BASE.rstrip('/')}:
                self.send_response(302)
                self.send_header('Location', BASE)
                self.end_headers()
            elif path.startswith(BASE):
                return super().send_head()
            else:
                self.send_error(404)

        def translate_path(self, path):
            return super().translate_path('/' + path.removeprefix(BASE))

        def list_directory(self, path):
            self.send_error(404)

    with ThreadingHTTPServer(('localhost', port), MountedGuide) as server:
        print(f'Serving http://localhost:{port}{BASE}', flush=True)
        server.serve_forever()


def add_prepare_args(parser):
    parser.add_argument('--firmware', type=Path)
    parser.add_argument('--screenshots', type=Path)
    parser.add_argument('--from-published', type=Path)
    parser.add_argument('--release', action='store_true')
    parser.add_argument('--apt-url', default=PAGES_URL)
    parser.add_argument('--fingerprint')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='action', required=True)
    prepare = sub.add_parser('prepare')
    add_prepare_args(prepare)
    build = sub.add_parser('build')
    add_prepare_args(build)
    build.add_argument('--out', type=Path, default=OUT)
    check = sub.add_parser('check')
    check.add_argument('--site', type=Path, default=OUT)
    check.add_argument('--allow-apt', action='store_true')
    local = sub.add_parser('serve')
    local.add_argument('--site', type=Path, default=OUT)
    local.add_argument('--port', type=int, default=8000)
    merge = sub.add_parser('combine')
    merge.add_argument('--site', type=Path, default=OUT)
    merge.add_argument('--apt', type=Path, required=True)
    merge.add_argument('--out', type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        if args.action == 'prepare':
            output = prepare_astro(args)
            print(f'Prepared {output}')
        elif args.action == 'build':
            target = build_site(args.out, args)
            print(f'Built {target}')
        elif args.action == 'check':
            check_site(args.site, allow_apt=args.allow_apt)
            print('Guide pages, links, SVG IDs and search index passed')
        elif args.action == 'serve':
            serve(args.site, args.port)
        else:
            combine(args.site, args.apt, args.out)
            print(f'Combined guide and verified apt paths in {args.out}')
    except (GuideError, OSError, KeyError, subprocess.CalledProcessError) as error:
        print(f'guide: {error}', file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 0
    return 0


if __name__ == '__main__':
    sys.exit(main())

"""Prebuilt GHCR CI image tagging, manifest inspection, and --ci-images output."""
import base64
import datetime
import hashlib
import json
import os
import sys
import time
import urllib.error
import urllib.request

from . import config

CI_IMAGE_RUNNERS = {'amd64': 'ubuntu-latest', 'arm64': 'ubuntu-24.04-arm'}

CI_IMAGES = (
    config.CiImage('image-base', 'base', 'ubuntu-26.04', 'ubuntu:26.04', 'tools/ci.Dockerfile',
                   (('RELEASE', '26.04'), ('PROFILE', 'base')), ('amd64',), ('native-tests', 'apt-repo')),
    config.CiImage('image-host', 'host', 'ubuntu-26.04', 'ubuntu:26.04', 'tools/ci.Dockerfile',
                   (('RELEASE', '26.04'), ('PROFILE', 'host')), ('amd64', 'arm64'),
                   ('host-linux-tests', 'linux-package')),
    config.CiImage('image-agent-2604', 'agent', 'ubuntu-26.04', 'ubuntu:26.04', 'tools/ci.Dockerfile',
                   (('RELEASE', '26.04'), ('PROFILE', 'agent')), ('amd64',), ('agent',)),
    config.CiImage('image-agent-2404', 'agent', 'ubuntu-24.04', 'ubuntu:24.04', 'tools/ci.Dockerfile',
                   (('RELEASE', '24.04'), ('PROFILE', 'agent')), ('amd64', 'arm64'), ('linux-package',)),
    config.CiImage('image-ros-lyrical', 'ros', 'lyrical', 'ros:lyrical', 'tools/ros.Dockerfile',
                   (('DISTRO', 'lyrical'), ('PROFILE', 'ros')), ('amd64',), ('ros',)),
    config.CiImage('image-ros-jazzy', 'ros', 'jazzy', 'ros:jazzy', 'tools/ros.Dockerfile',
                   (('DISTRO', 'jazzy'), ('PROFILE', 'ros')), ('amd64',), ('ros',)),
    config.CiImage('image-ros-deb-lyrical', 'ros-deb', 'lyrical', 'ros:lyrical', 'tools/ros.Dockerfile',
                   (('DISTRO', 'lyrical'), ('PROFILE', 'ros-deb')), ('amd64', 'arm64'), ('ros-deb',)),
    config.CiImage('image-ros-deb-jazzy', 'ros-deb', 'jazzy', 'ros:jazzy', 'tools/ros.Dockerfile',
                   (('DISTRO', 'jazzy'), ('PROFILE', 'ros-deb')), ('amd64', 'arm64'), ('ros-deb',)),
    config.CiImage('image-arm', 'arm', 'ubuntu-26.04', 'ubuntu:26.04', 'tools/ci.Dockerfile',
                   (('RELEASE', '26.04'), ('PROFILE', 'arm')), ('amd64',), ('fw-h723',)),
)


def ci_image_epoch(epoch=None):
    """Monthly UTC epoch (YYYY-MM) rotating prebuilt CI image tags for archive updates."""
    if epoch is not None:
        return epoch
    env_epoch = os.environ.get('DRIVELINK_IMAGE_EPOCH', '').strip()
    if env_epoch:
        return env_epoch
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m')


def ci_image_hash(dockerfile, epoch=None):
    """Short hash of monthly epoch, tools/setup_linux.sh, and `dockerfile` (CRLF-normalized)."""
    digest = hashlib.sha256()
    digest.update(f'epoch\0{ci_image_epoch(epoch)}\0'.encode('utf-8'))
    for rel in ('tools/setup_linux.sh', dockerfile):
        data = (config.ROOT / rel).read_bytes().replace(b'\r\n', b'\n')
        digest.update(rel.encode('utf-8') + b'\0' + data + b'\0')
    return digest.hexdigest()[:12]


def ci_image_tag(spec, epoch=None):
    return f'{spec.profile}-{spec.base}-{ci_image_hash(spec.dockerfile, epoch=epoch)}'


def ci_image_ref(spec, owner, epoch=None):
    return f'ghcr.io/{owner.lower()}/drivelink-ci:{ci_image_tag(spec, epoch=epoch)}'


def ci_images(owner, epoch=None):
    return {spec.key: ci_image_ref(spec, owner, epoch=epoch) for spec in CI_IMAGES}


def _ghcr_fetch(url, headers, *, retries=2):
    for attempt in range(retries + 1):
        req = urllib.request.Request(url, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=15) as resp:
                return resp.status, resp.read()
        except urllib.error.HTTPError as error:
            if error.code < 500 or attempt == retries:
                return error.code, b''
        except (urllib.error.URLError, TimeoutError, OSError):
            if attempt == retries:
                return 0, b''
        time.sleep(1.0 * (attempt + 1))
    return 0, b''


def ci_image_manifest_arches(owner, tag, token=None, fetch=None):
    """Return Linux architectures published on GHCR for `<owner>/drivelink-ci:<tag>`.

    Returns an empty set only when the manifest tag is genuinely absent (HTTP 404).
    Raises GhcrError on network, auth, or malformed registry responses.
    """
    fetcher = fetch or _ghcr_fetch
    repo = f'{owner.lower()}/drivelink-ci'
    token_url = f'https://ghcr.io/token?service=ghcr.io&scope=repository:{repo}:pull'
    token_headers = {}
    if token:
        creds = base64.b64encode(f'{owner.lower()}:{token}'.encode('utf-8')).decode('ascii')
        token_headers['Authorization'] = f'Basic {creds}'
    status, body = fetcher(token_url, token_headers)
    if token and status in (401, 403):
        status, body = fetcher(token_url, {})
    if status != 200:
        raise config.GhcrError(f'GHCR token request failed for {repo}:{tag} (status {status})')
    try:
        bearer = json.loads(body.decode('utf-8')).get('token')
    except (UnicodeDecodeError, ValueError, AttributeError) as error:
        raise config.GhcrError(f'GHCR token response invalid for {repo}:{tag}: {error}') from error
    if not bearer:
        raise config.GhcrError(f'GHCR token response missing token for {repo}:{tag}')

    accept = ', '.join((
        'application/vnd.oci.image.index.v1+json',
        'application/vnd.docker.distribution.manifest.list.v2+json',
        'application/vnd.oci.image.manifest.v1+json',
        'application/vnd.docker.distribution.manifest.v2+json',
    ))
    status, body = fetcher(
        f'https://ghcr.io/v2/{repo}/manifests/{tag}',
        {'Authorization': f'Bearer {bearer}', 'Accept': accept},
    )
    if status == 404:
        return set()
    if status != 200:
        raise config.GhcrError(f'GHCR manifest lookup failed for {repo}:{tag} (status {status})')
    try:
        doc = json.loads(body.decode('utf-8'))
    except (UnicodeDecodeError, ValueError) as error:
        raise config.GhcrError(f'GHCR manifest JSON invalid for {repo}:{tag}: {error}') from error
    if not isinstance(doc, dict):
        raise config.GhcrError(f'GHCR manifest payload is not a JSON object for {repo}:{tag}')

    manifests = doc.get('manifests')
    if isinstance(manifests, list):
        arches = set()
        for entry in manifests:
            if not isinstance(entry, dict):
                continue
            plat = entry.get('platform')
            if isinstance(plat, dict) and plat.get('os') == 'linux':
                arch = plat.get('architecture')
                if arch and arch != 'unknown':
                    arches.add(arch)
        return arches

    config_ref = doc.get('config')
    digest = config_ref.get('digest') if isinstance(config_ref, dict) else None
    if not digest:
        raise config.GhcrError(f'GHCR manifest missing config digest for {repo}:{tag}')
    status, body = fetcher(
        f'https://ghcr.io/v2/{repo}/blobs/{digest}',
        {'Authorization': f'Bearer {bearer}'},
    )
    if status != 200:
        raise config.GhcrError(f'GHCR config blob lookup failed for {repo}:{tag} (status {status})')
    try:
        cfg = json.loads(body.decode('utf-8'))
    except (UnicodeDecodeError, ValueError) as error:
        raise config.GhcrError(f'GHCR config blob JSON invalid for {repo}:{tag}: {error}') from error
    if not isinstance(cfg, dict):
        raise config.GhcrError(f'GHCR config blob payload is not a JSON object for {repo}:{tag}')
    if cfg.get('os') == 'linux':
        arch = cfg.get('architecture')
        if arch and arch != 'unknown':
            return {arch}
    return set()


def ci_missing_images(owner, selected_jobs=None, selected_arches=None, check_arches=None,
                      *, allow_push=False, stock=False, epoch=None):
    """Compute CI image refs and missing per-arch builds / manifests."""
    if stock:
        return {
            'images': {spec.key: spec.stock for spec in CI_IMAGES},
            'build_images': False,
            'missing_builds': {'include': []},
            'missing_manifests': [],
        }
    if check_arches is None:
        token = os.environ.get('GHCR_TOKEN') or None
        check_arches = lambda own, tag: ci_image_manifest_arches(own, tag, token=token)
    images = ci_images(owner, epoch=epoch)
    missing_builds = []
    missing_manifests = []
    for spec in CI_IMAGES:
        if selected_jobs is not None and not any(selected_jobs.get(job) for job in spec.jobs):
            continue
        needed_arches = [a for a in spec.arches if selected_arches is None or a in selected_arches]
        if not needed_arches:
            needed_arches = list(spec.arches)
        present = check_arches(owner, ci_image_tag(spec, epoch=epoch))
        if not (set(needed_arches) <= present):
            if allow_push:
                ref = images[spec.key]
                missing_manifests.append({'key': spec.key, 'ref': ref, 'arches': list(spec.arches)})
                for arch in spec.arches:
                    missing_builds.append({
                        'key': spec.key,
                        'ref': ref,
                        'arch': arch,
                        'runner': CI_IMAGE_RUNNERS[arch],
                        'dockerfile': spec.dockerfile,
                        'build_args': [f'{k}={v}' for k, v in spec.build_args],
                    })
            else:
                images[spec.key] = spec.stock
                print(f'note: {spec.key} missing for {needed_arches}; falling back to {spec.stock}',
                      file=sys.stderr, flush=True)
    return {
        'images': images,
        'build_images': bool(missing_builds),
        'missing_builds': {'include': missing_builds},
        'missing_manifests': missing_manifests,
    }


def print_ci_images(owner, jobs_json=None, check_ghcr=False, *, allow_push=False, stock=False, epoch=None):
    selected_jobs = None
    selected_arches = None
    if jobs_json:
        parsed = json.loads(jobs_json)
        if isinstance(parsed, dict) and isinstance(parsed.get('jobs'), dict):
            selected_jobs = parsed['jobs']
            if isinstance(parsed.get('arches'), list):
                selected_arches = parsed['arches']
        else:
            selected_jobs = parsed
    try:
        if stock or check_ghcr:
            payload = ci_missing_images(
                owner,
                selected_jobs=selected_jobs,
                selected_arches=selected_arches,
                allow_push=allow_push,
                stock=stock,
                epoch=epoch,
            )
        else:
            payload = {'images': ci_images(owner, epoch=epoch)}
    except config.GhcrError as error:
        prefix = '::error::' if config.GROUPS else ''
        print(f'{prefix}validate.py --ci-images: {error}', file=sys.stderr, flush=True)
        return 1
    print(json.dumps(payload, separators=(',', ':')), flush=True)
    return 0

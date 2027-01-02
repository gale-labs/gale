#!/usr/bin/env python3
"""Prepare an append-only Gale bump in a checkout of openxlings/xim-pkgindex."""
import argparse
import base64
import hashlib
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile
import zipfile


RECIPE = Path('pkgs/g/gale.lua')
TEST = Path('tests/g/test_gale.py')
RELEASES = 'https://github.com/gale-labs/gale/releases'
PLATFORMS = [('linux', 'x86_64', 'linux-x86_64.tar.gz'),
             ('macosx', 'aarch64', 'macos-arm64.tar.gz'),
             ('windows', 'x86_64', 'windows-x86_64.zip')]


def verify_assets(assets, tag):
    # Use the same trust anchor as the built-in updater, not one from the release.
    core = Path(__file__).resolve().parents[1] / 'core/src/lr_update.cpp'
    key = re.search(r'kReleaseSigningPublicKeyB64\s*=\s*"([^"]+)"', core.read_text()).group(1)
    manifest = assets / 'SHA256SUMS'
    with tempfile.TemporaryDirectory() as tmp:
        public, signature = Path(tmp) / 'key.der', Path(tmp) / 'signature'
        public.write_bytes(bytes.fromhex('302a300506032b6570032100') + base64.b64decode(key, validate=True))
        signature.write_bytes(base64.b64decode((assets / 'SHA256SUMS.sig').read_bytes().strip(), validate=True))
        subprocess.run(['openssl', 'pkeyutl', '-verify', '-pubin', '-keyform', 'DER', '-inkey', public,
                        '-rawin', '-in', manifest, '-sigfile', signature], check=True)
    sums = manifest.read_text().splitlines()
    hashes = {}
    for _, _, suffix in PLATFORMS:
        path = assets / f'gale-{tag}-{suffix}'
        with path.open('rb') as f:
            digest = hashlib.file_digest(f, 'sha256').hexdigest()
        if sums.count(f'{digest}  {path.name}') != 1:
            raise ValueError(f'Checksum mismatch: {path.name}')
        windows = suffix.endswith('.zip')
        with (zipfile.ZipFile(path) if windows else tarfile.open(path)) as archive:
            names = archive.namelist() if windows else archive.getnames()
        root = path.name.removesuffix('.zip' if windows else '.tar.gz')
        for program in ('gale', 'gale-desktop'):
            if f'{root}/{program}{".exe" if windows else ""}' not in names:
                raise ValueError(f'Missing {program} in {path.name}')
        hashes[suffix] = digest
    return hashes


def replace_once(text, before, after):
    if text.count(before) != 1:
        raise ValueError(f'Unexpected index format: {before!r}')
    return text.replace(before, after)


def bump(recipe, test, version, hashes):
    latest = re.findall(r'\["latest"\] = \{ ref = "([0-9]+\.[0-9]+\.[0-9]+)" \}', recipe)
    if len(latest) != 3 or len(set(latest)) != 1:
        raise ValueError('Inconsistent platform latest references')
    old = latest[0]
    if tuple(map(int, version.split('.'))) <= tuple(map(int, old.split('.'))):
        return recipe, test
    if f'["{version}"]' in recipe:
        raise ValueError('Published entries must not be modified')
    urls = []
    for platform, arch, suffix in PLATFORMS:
        url = f'{RELEASES}/download/v{version}/gale-v{version}-{suffix}'
        urls.append(url)
        start = recipe.index(f'\n        {platform} = {{', recipe.index('\n    xpm = {'))
        end = recipe.index('\n        },', start)
        anchor = f'["latest"] = {{ ref = "{old}" }},'
        entry = f'''["latest"] = {{ ref = "{version}" }},
            ["{version}"] = {{
                {arch} = {{
                    url = "{url}",
                    sha256 = "{hashes[suffix]}",
                }},
            }},'''
        recipe = recipe[:start] + replace_once(recipe[start:end], anchor, entry) + recipe[end:]

    # Preserve the assertions about all older archives. Decouple the moving
    # latest test from historical resource tests on the first automated bump.
    needle = f'        assert meta.raw_content.count(\'["latest"] = {{ ref = "{old}" }}\') == 3'
    if 'def test_latest(self, meta):' not in test:
        test = replace_once(test, needle, '\n    @pytest.mark.static\n    def test_latest(self, meta):\n' + needle)
    test = replace_once(test, needle, needle.replace(old, version))
    test = replace_once(test, f'"gale --version", contains="{old}"', f'"gale --version", contains="{version}"')
    marker = '    @pytest.mark.static\n    def test_latest(self, meta):'
    rows = ''.join(f'            ("{url}",\n             "{hashes[suffix]}"),\n'
                   for url, (_, _, suffix) in zip(urls, PLATFORMS))
    test = replace_once(test, marker, f'''    @pytest.mark.static
    def test_v{version.replace('.', '_')}_assets(self, meta):
        for url, digest in [
{rows}        ]:
            assert url in meta.raw_content
            assert digest in meta.raw_content

''' + marker)
    return recipe, test


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tag')
    parser.add_argument('assets', type=Path)
    parser.add_argument('index', type=Path)
    args = parser.parse_args()
    if not re.fullmatch(r'v[0-9]+\.[0-9]+\.[0-9]+', args.tag):
        parser.error('Expected vX.Y.Z')
    hashes = verify_assets(args.assets, args.tag)
    paths = [args.index / p for p in (RECIPE, TEST)]
    if any(p.is_symlink() or not p.resolve().is_relative_to(args.index.resolve()) for p in paths):
        parser.error('Unexpected index paths')
    original = tuple(p.read_text() for p in paths)
    updated = bump(*original, args.tag[1:], hashes)
    if updated == original:
        print('Index is already current or newer.')
        return
    compile(updated[1], str(TEST), 'exec')
    for path, content in zip(paths, updated):
        path.write_text(content)
    for suffix, digest in hashes.items():
        print(f'{digest}  gale-{args.tag}-{suffix}')


if __name__ == '__main__':
    main()

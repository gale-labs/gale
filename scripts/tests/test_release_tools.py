#!/usr/bin/env python3
"""Pure packaging contracts plus isolated helper smoke tests; no installation."""
import importlib.util
import hashlib
import io
import json
import os
from pathlib import Path
import plistlib
import struct
import subprocess
import tempfile
import tarfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]


def module(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / 'scripts' / (name + '.py'))
    result = importlib.util.module_from_spec(spec)
    import sys
    with patch.object(sys, 'path', [str(ROOT / 'scripts'), *sys.path]):
        spec.loader.exec_module(result)
    return result


class ReleaseTools(unittest.TestCase):
    def test_loader_comes_from_elf_interpreter_not_system_ldd(self):
        helper = module('stage_linux_release')
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'lib').mkdir()
            (root / 'lib64').mkdir()
            (root / 'lib/libc.so.6').write_text('fixture')
            loader = root / 'lib64/ld-linux-x86-64.so.2'
            loader.write_text('fixture')
            # Linux ldd always prints POSIX paths, independent of the host
            # running this pure contract test (Windows drive paths do not).
            printed_libc = '/fixture/lib/libc.so.6'
            def commands(*args):
                if args[0] == 'ldd':
                    return 'libc.so.6 => ' + printed_libc + ' (0x0)\n/lib64/ld-linux-x86-64.so.2 (0x0)'
                return str(loader)
            real_resolve = Path.resolve
            def resolve(path, *args, **kwargs):
                if path.as_posix() == printed_libc:
                    return real_resolve(root / 'lib/libc.so.6', *args, **kwargs)
                return real_resolve(path, *args, **kwargs)
            with patch.object(helper, 'run', commands), patch.object(Path, 'resolve', resolve):
                self.assertEqual(helper.closure(root / 'program')['ld-linux-x86-64.so.2'], loader.resolve())

    def test_staged_linux_copies_are_stripped_before_relocation(self):
        helper = module('stage_linux_release')
        self.assertEqual(helper.stripOptions('libc.so.6'), [])
        self.assertEqual(helper.stripOptions('ld-linux-x86-64.so.2'), [])
        self.assertEqual(helper.stripOptions('libglib-2.0.so.0'), ['--strip-debug'])
        calls = []
        def fake_run(*args):
            calls.append(args)
            if args[:2] == ('patchelf', '--print-interpreter'):
                return '/lib64/ld-linux-x86-64.so.2'
            return ''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cli = root / 'cli'
            desktop = root / 'desktop'
            for path in (cli, desktop):
                path.write_text('fixture')
                path.chmod(0o755)
            libc = root / 'libc.so.6'
            libc.write_text('fixture')
            loader = root / 'ld-linux-x86-64.so.2'
            loader.write_text('fixture')
            lib = root / 'libglib-2.0.so.0'
            lib.write_text('fixture')
            resources = root / 'desktop.resources/huxerui'
            resources.mkdir(parents=True)
            (resources / 'resources.bin').write_text('fixture')
            libraries = {'libc.so.6': libc, 'ld-linux-x86-64.so.2': loader,
                         'libglib-2.0.so.0': lib}
            output = root / 'out'
            with patch.object(helper, 'closure', return_value=libraries), \
                 patch.object(helper, 'run', side_effect=fake_run), \
                 patch.object(helper, 'patch_file', return_value=True), \
                 patch.object(helper.subprocess, 'check_output', return_value=''), \
                 patch.object(helper.subprocess, 'run'):
                helper.stage(cli, desktop, output)
            def index(entry):
                return calls.index(entry)
            glib_copy = output / 'lib/desktop/libglib-2.0.so.0'
            self.assertIn(('strip', '--strip-debug', str(glib_copy)), calls)
            self.assertNotIn(('strip', '--strip-debug', str(output / 'lib/desktop/libc.so.6')), calls)
            self.assertNotIn(('strip', '--strip-debug', str(output / 'lib/desktop/ld-linux-x86-64.so.2')), calls)
            for name in ('gale', 'lib/desktop/gale-desktop.bin'):
                target = output / name
                self.assertIn(('strip', '--strip-unneeded', str(target)), calls)
                self.assertLess(index(('strip', '--strip-unneeded', str(target))),
                                index(('patchelf', '--set-rpath', '$ORIGIN', str(target))))
            # Provenance still describes the source payload, not the stripped copy.
            provenance = json.loads((output / 'RUNTIME-LIBRARIES.json').read_text())
            self.assertEqual({entry['name'] for entry in provenance},
                             {'libc.so.6', 'ld-linux-x86-64.so.2', 'libglib-2.0.so.0'})
            self.assertTrue(all('sha256_before_relocation' in entry for entry in provenance))

    def test_linux_installer_installs_the_desktop_app_and_a_menu_entry(self):
        # The Linux tarball has no installer of its own, so install.sh is the
        # only thing that turns it into something a person can launch from the
        # menu. Downloading just the CLI binary is the bug this asserts against.
        script = (ROOT / 'scripts/install.sh').read_text()
        self.assertIn('--cli-only', script)
        self.assertIn('gale.desktop.in', script)
        self.assertIn('"$MENU_DIR/gale.desktop"', script)
        self.assertIn('APP_DIR="${PREFIX}/lib/gale"', script)
        # The desktop path must fetch the archive, not the bare binary.
        self.assertIn('gale-${PLATFORM}.tar.gz', script)
        # --service is a server install and must not drag the GUI along.
        self.assertIn('--service) INSTALL_SERVICE=1; INSTALL_DESKTOP=0', script)

    def test_staged_linux_package_carries_a_menu_entry_template(self):
        helper = module('stage_linux_release')
        source = (ROOT / 'scripts/stage_linux_release.py').read_text()
        self.assertIn('gale.desktop.in', source)
        # Paths cannot be baked into the archive: it is extracted anywhere.
        self.assertIn('@EXEC@', source)
        self.assertIn('@ICON@', source)
        # GIO's dlopened modules need libgcc_s, which ldd never reports.
        self.assertTrue(hasattr(helper, 'gccRuntime'))

    def test_cli_pins_a_glibc_that_matches_the_documented_floor(self):
        # mcpp's index `latest` is 2.44.3, whose libm versions cosh/sinh as
        # GLIBC_2.44. quickjs calls both, so an unpinned CLI silently demands a
        # newer loader than README promises and refuses to start on an older
        # distribution. The pin belongs to cli/, not the workspace: the desktop
        # member stages its own loader and genuinely needs 2.44.
        cli = (ROOT / 'cli/mcpp.toml').read_text()
        self.assertIn('sysroot = "xim:glibc@2.39"', cli)
        workspace = (ROOT / 'mcpp.toml').read_text()
        self.assertNotIn('sysroot =', workspace)

    def test_runner_staging_is_not_a_private_runtime_dependency(self):
        helper = module('stage_linux_release')
        stage = Path('/home/runner/work/project/staging/package')
        helper.reject_private_paths('libc.so => ' + stage.as_posix() + '/lib/desktop/libc.so (0x0)', stage)
        with self.assertRaises(RuntimeError):
            helper.reject_private_paths('libc.so => /home/runner/.mcpp/registry/libc.so (0x0)', stage)

    def test_license_manifest_covers_runtime_and_vendored_notices(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            vendor = root / 'home/registry/data/xpkgs/compat-x-huxerui/0.5.5/huxerui-0.5.5'
            vendor.mkdir(parents=True)
            (vendor / 'LICENSE').write_text('fixture upstream notice')
            (vendor / 'private-config.json').write_text('not a license; never distribute')
            sources = root / 'runtime.tar'
            with tarfile.open(sources, 'w') as archive:
                text = b'fixture runtime license'
                entry = tarfile.TarInfo('runtime/licenses/glib/COPYING')
                entry.size = len(text)
                archive.addfile(entry, io.BytesIO(text))
            output = root / 'notices'
            with patch.dict(os.environ, {'MCPP_HOME': str(root / 'home')}):
                module('stage_licenses').stage(output, sources)
            manifest = json.loads((output / 'LICENSE-MANIFEST.json').read_text())
            files = {path.relative_to(output).as_posix() for path in output.rglob('*')
                     if path.is_file() and path.name != 'LICENSE-MANIFEST.json'}
            self.assertEqual({entry['path'] for entry in manifest}, files)
            self.assertEqual(len(manifest), 3)
            for entry in manifest:
                self.assertEqual(entry['sha256'], hashlib.sha256((output / entry['path']).read_bytes()).hexdigest())
            self.assertFalse(any('private-config' in name for name in files))

    def test_program_selection_does_not_pick_the_gui_or_tests(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for relative in ['platform/hash/bin/cli/gale',
                             'platform/hash/bin/desktop/gale-desktop',
                             'platform/hash/bin/test_gale']:
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('fixture')
            selected = module('find_program').find_program(root, 'cli', 'gale')
            self.assertEqual(selected, root / 'platform/hash/bin/cli/gale')

    def test_icon_is_deterministic(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / 'icon.ico'
            module('make_tray_icon').make_icon(ROOT / 'desktop/assets/gale.png', output)
            self.assertEqual(output.read_bytes(), (ROOT / 'desktop/assets/gale.ico').read_bytes())
            self.assertEqual(struct.unpack_from('<HHH', output.read_bytes()), (0, 1, 1))

    def test_macos_bundle_has_numeric_version_resources_and_notices(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / 'program'
            source.write_text('fixture executable')
            # Native Python passes Windows paths verbatim; Git Bash needs
            # slash-form drive paths, and System32's WSL bash is not this shell.
            bash = str(Path(os.environ.get('PROGRAMFILES', 'C:/Program Files')) / 'Git/bin/bash.exe') if os.name == 'nt' else 'bash'
            reply = subprocess.run([bash, (ROOT / 'scripts/make_macos_app.sh').as_posix(), '--binary', source.as_posix(),
                '--version', 'v0.5.0', '--output', (root / 'output').as_posix(), '--no-sign'], capture_output=True,
                env=os.environ | {'MACOSX_DEPLOYMENT_TARGET': '14.0'})
            self.assertEqual(reply.returncode, 0, reply.stderr.decode('utf-8', errors='replace'))
            app = root / 'output/gale.app/Contents'
            info = plistlib.loads((app / 'Info.plist').read_bytes())
            self.assertEqual(info['CFBundleShortVersionString'], '0.5.0')
            self.assertEqual(info['CFBundleVersion'], '0.5.0')
            self.assertEqual(info['LSMinimumSystemVersion'], '14.0')
            self.assertTrue(info['LSUIElement'])
            self.assertTrue((app / 'MacOS/assets/gale.png').is_file())
            for name in ['LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md']:
                self.assertTrue((app / 'Resources' / name).is_file())

    def test_windows_installer_uses_scoped_path_and_does_not_kill_other_installs(self):
        source = (ROOT / 'scripts/make_windows_installer.iss').read_text(encoding='utf-8')
        self.assertIn('HKEY_CURRENT_USER', source)
        self.assertIn('EnvironmentRoot', source)
        self.assertNotIn("'/F /IM", source)
        self.assertNotIn('http://127.0.0.1:8787/__gale/shutdown', source)
        self.assertIn('assets\\*', source)
        self.assertIn("FileExists(ExpandConstant('{app}\\.gale-path-added'))", source)
        self.assertNotIn('Type: filesandordirs; Name: "{app}"', source)

    def test_release_requires_tests_and_passes_app_to_installer(self):
        source = (ROOT / '.github/workflows/release.yml').read_text(encoding='utf-8')
        self.assertNotIn('continue-on-error: true', source)
        self.assertIn('mcpp test -p core --profile release', source)
        self.assertIn('--app "$app"', source)
        self.assertIn('stage_linux_release.py', source)
        ci = (ROOT / '.github/workflows/ci.yml').read_text(encoding='utf-8')
        self.assertNotIn("-name 'gale*'", ci)

    def test_linux_installer_stages_and_rolls_back_on_broken_desktop_package(self):
        if os.name == 'nt' or os.uname().sysname != 'Linux':
            self.skipTest('Linux shell installer staging check runs on Linux')
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dist = root / 'dist'
            dist.mkdir()
            prefix = root / 'prefix with spaces'
            bin_dir = prefix / 'bin'
            app_dir = prefix / 'lib' / 'gale'
            bin_dir.mkdir(parents=True)
            app_dir.mkdir(parents=True)
            (bin_dir / 'gale').write_text('#!/bin/sh\necho old-cli\n', encoding='utf-8')
            (bin_dir / 'gale').chmod(0o755)
            (app_dir / 'gale-desktop').write_text('#!/bin/sh\necho old-desktop\n', encoding='utf-8')
            (app_dir / 'gale-desktop').chmod(0o755)
            (app_dir / 'lib' / 'desktop').mkdir(parents=True)
            (app_dir / 'lib' / 'desktop' / 'gale-desktop.bin').write_text('#!/bin/sh\necho old-bin\n', encoding='utf-8')
            (app_dir / 'lib' / 'desktop' / 'gale-desktop.bin').chmod(0o755)
            (app_dir / 'keep-marker').write_text('previous-install', encoding='utf-8')

            def write_tarball(desktop_exit_code: int, extra_file: str, include_bin: bool = True, multi_root: bool = False):
                pkg = root / f'pkg-{desktop_exit_code}-{extra_file}'
                pkg.mkdir(parents=True)
                (pkg / 'gale').write_text('#!/bin/sh\necho new-cli\n', encoding='utf-8')
                (pkg / 'gale').chmod(0o755)
                (pkg / 'gale-desktop').write_text(
                    f'#!/bin/sh\necho new-desktop\nexit {desktop_exit_code}\n', encoding='utf-8'
                )
                (pkg / 'gale-desktop').chmod(0o755)
                if include_bin:
                    (pkg / 'lib' / 'desktop').mkdir(parents=True)
                    (pkg / 'lib' / 'desktop' / 'gale-desktop.bin').write_text('elf-stub', encoding='utf-8')
                    (pkg / 'lib' / 'desktop' / 'gale-desktop.bin').chmod(0o755)
                (pkg / 'gale.desktop.in').write_text('[Desktop Entry]\nExec=@EXEC@\nIcon=@ICON@\n', encoding='utf-8')
                (pkg / extra_file).write_text('marker', encoding='utf-8')
                arch = os.uname().machine
                platform = 'linux-x86_64' if arch in ('x86_64', 'amd64') else f'linux-{arch}'
                tar_path = dist / f'gale-{platform}.tar.gz'
                with tarfile.open(tar_path, 'w:gz') as tar:
                    for item in pkg.rglob('*'):
                        tar.add(item, arcname=f'gale/{item.relative_to(pkg).as_posix()}')
                        if multi_root:
                            tar.add(item, arcname=f'gale-dup/{item.relative_to(pkg).as_posix()}')
                (dist / f'gale-{platform}.tar.gz.sha256').write_text(
                    hashlib.sha256(tar_path.read_bytes()).hexdigest() + f'  {tar_path.name}\n',
                    encoding='utf-8',
                )

            env = os.environ | {
                'HOME': str(root / 'home'),
                'XDG_DATA_HOME': str(root / 'xdg'),
                'GALE_RELEASE_BASE': str(dist),
            }
            # 1. A broken desktop launcher must abort BEFORE clobbering the old install.
            write_tarball(1, 'broken-marker')
            fail_run = subprocess.run(
                ['bash', str(ROOT / 'scripts/install.sh'), '--prefix', str(prefix)],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(fail_run.returncode, 0)
            self.assertTrue((app_dir / 'keep-marker').is_file())
            self.assertIn('old-cli', (bin_dir / 'gale').read_text(encoding='utf-8'))
            self.assertFalse(list((prefix / 'lib').glob('gale.new.*')))
            self.assertFalse((root / 'xdg/applications/gale.desktop').exists())

            # 2. Ambiguous multi-root package must be rejected cleanly.
            write_tarball(0, 'dup-marker', multi_root=True)
            dup_run = subprocess.run(
                ['bash', str(ROOT / 'scripts/install.sh'), '--prefix', str(prefix)],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(dup_run.returncode, 0)
            self.assertTrue((app_dir / 'keep-marker').is_file())

            # 3. CLI rename failure after app move rolls back both app and CLI, leaving clean state.
            write_tarball(0, 'mv-fail-marker')
            shim_dir = root / 'shim'
            shim_dir.mkdir()
            (shim_dir / 'mv').write_text(
                f'#!/bin/sh\nsaw_staged=0\nlast=""\n'
                f'for arg in "$@"; do\n'
                f'  last="$arg"\n'
                f'  case "$arg" in *.new.*) saw_staged=1 ;; esac\n'
                f'done\n'
                f'if [ "$saw_staged" -eq 1 ] && [ "$last" = "{bin_dir / "gale"}" ]; then exit 1; fi\n'
                f'exec /bin/mv "$@"\n',
                encoding='utf-8',
            )
            (shim_dir / 'mv').chmod(0o755)
            shim_env = env | {'PATH': f"{shim_dir}:{env['PATH']}"}
            mv_fail = subprocess.run(
                ['bash', str(ROOT / 'scripts/install.sh'), '--prefix', str(prefix)],
                env=shim_env, capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(mv_fail.returncode, 0)
            self.assertTrue((app_dir / 'keep-marker').is_file())
            self.assertFalse((app_dir / 'mv-fail-marker').exists())
            self.assertIn('old-cli', (bin_dir / 'gale').read_text(encoding='utf-8'))
            self.assertFalse((prefix / 'lib' / 'gale.txn.d').exists())

            # 4. A healthy archive replaces cleanly (including spaced prefix) and drops legacy markers.
            write_tarball(0, 'healthy-marker')
            ok_run = subprocess.run(
                ['bash', str(ROOT / 'scripts/install.sh'), '--prefix', str(prefix)],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertEqual(ok_run.returncode, 0, ok_run.stderr)
            self.assertTrue((app_dir / 'healthy-marker').is_file())
            self.assertFalse((app_dir / 'keep-marker').exists())
            self.assertIn('new-cli', (bin_dir / 'gale').read_text(encoding='utf-8'))
            self.assertTrue((root / 'xdg/applications/gale.desktop').is_file())

            # 5. Directory or dangling symlink at CLI destination must fail BEFORE touching app/dest.
            bad_prefix = root / 'bad-cli-dest'
            (bad_prefix / 'bin' / 'gale').mkdir(parents=True)
            (bad_prefix / 'bin' / 'gale' / 'sentinel').write_text('keep', encoding='utf-8')
            dir_fail = subprocess.run(
                ['bash', str(ROOT / 'scripts/install.sh'), '--prefix', str(bad_prefix)],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(dir_fail.returncode, 0)
            self.assertTrue((bad_prefix / 'bin' / 'gale' / 'sentinel').is_file())
            self.assertFalse((bad_prefix / 'lib' / 'gale').exists())

            sym_prefix = root / 'sym-cli-dest'
            (sym_prefix / 'bin').mkdir(parents=True)
            (sym_prefix / 'bin' / 'gale').symlink_to('/nonexistent/target')
            sym_fail = subprocess.run(
                ['bash', str(ROOT / 'scripts/install.sh'), '--cli-only', '--prefix', str(sym_prefix)],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertNotEqual(sym_fail.returncode, 0)
            self.assertTrue((sym_prefix / 'bin' / 'gale').is_symlink())

            # 6. Prior uncommitted TXN directory is automatically rolled back on next run.
            txn = prefix / 'lib' / 'gale.txn.d'
            txn.mkdir()
            (app_dir / 'partial-crash').write_text('bad', encoding='utf-8')
            backup_app = prefix / 'lib' / 'gale.bak.999999'
            backup_app.mkdir()
            (backup_app / 'gale-desktop').write_text('#!/bin/sh\necho old\n', encoding='utf-8')
            (backup_app / 'gale-desktop').chmod(0o755)
            (txn / 'app_target').write_text(str(app_dir), encoding='utf-8')
            (txn / 'app_backup').write_text(str(backup_app), encoding='utf-8')
            (txn / 'had_app').write_text('1', encoding='utf-8')
            (txn / 'had_bin').write_text('0', encoding='utf-8')
            recovered_run = subprocess.run(
                ['bash', str(ROOT / 'scripts/install.sh'), '--prefix', str(prefix)],
                env=env, capture_output=True, text=True, check=False,
            )
            self.assertEqual(recovered_run.returncode, 0, recovered_run.stderr)
            self.assertTrue((app_dir / 'healthy-marker').is_file())
            self.assertFalse((app_dir / 'partial-crash').exists())
            self.assertFalse(txn.exists())


if __name__ == '__main__':
    unittest.main()

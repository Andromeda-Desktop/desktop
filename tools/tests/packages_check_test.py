from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from packages_check import Package, audit, elf_result, package_list, scan
from packages_check_session import desktop_command, file_error


class PackagesCheckTest(unittest.TestCase):
    def setUp(self):
        self.work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.packages = self.work / 'artifacts with spaces'
        self.packages.mkdir()

    def arch_package(self, filename, name, version='1:2.1-1', replaces=''):
        archive = self.packages / f'{filename}.pkg.tar.zst'
        metadata = self.work / '.PKGINFO'
        metadata.write_text(f'pkgname = {name}\npkgver = {version}\n' + (f'replaces = {replaces}\n' if replaces else ''))
        sp.run(['bsdtar', '--zstd', '-cf', archive, '-C', self.work, metadata.name], check=True)
        return archive

    def deb(self, filename, name, version='2:2.1-1', replaces=''):
        archive = self.packages / f'{filename}_{version}_amd64.deb'
        metadata = self.work / 'deb/DEBIAN'
        metadata.mkdir(parents=True, exist_ok=True)
        (metadata / 'control').write_text(f'Package: {name}\nVersion: {version}\nArchitecture: amd64\n'
                                          'Maintainer: Test <test@example.invalid>\nDescription: package check fixture\n'
                                          + (f'Replaces: {replaces}\n' if replaces else ''))
        sp.run(['dpkg-deb', '--root-owner-group', '--build', metadata.parent, archive], check=True, stdout=sp.DEVNULL)
        return archive

    @unittest.skipUnless(shutil.which('bsdtar'), 'bsdtar required')
    def test_arch_metadata_clean_filter_and_duplicate(self):
        shell = self.arch_package('renamed-file-1.2.1', 'andromeda-shell-git', replaces='old-shell<1:3-1')
        for name in ('andromeda', 'andromeda-link', 'andromeda-link-window', 'desktop-git-debug'):
            self.arch_package(name, name)
        clean = package_list('arch', self.packages, clean=True)
        self.assertEqual(clean, {'andromeda-shell-git': Package(shell, '1:2.1-1', ('old-shell<1:3-1',))})
        self.assertEqual(set(package_list('arch', self.packages)), {*clean, 'andromeda', 'andromeda-link', 'andromeda-link-window'})
        self.arch_package('different-file-same-name', 'andromeda-shell-git')
        with self.assertRaisesRegex(ValueError, 'duplicate package andromeda-shell-git'):
            package_list('arch', self.packages)

    @unittest.skipUnless(shutil.which('dpkg-deb'), 'dpkg-deb required')
    def test_deb_metadata_and_link_variants(self):
        shell = self.deb('renamed-file', 'andromeda-shell', replaces='old-shell (<< 2:3-1)')
        ubuntu = self.deb('andromeda-link-window-ubuntu', 'andromeda-link-window')
        debian = self.deb('andromeda-link-window-debian', 'andromeda-link-window')
        self.deb('andromeda', 'andromeda')
        self.deb('andromeda-shell-dbgsym', 'andromeda-shell-dbgsym')
        self.assertEqual(package_list('26.04', self.packages, clean=True),
                         {'andromeda-shell': Package(shell, '2:2.1-1', ('old-shell (<< 2:3-1)',))})
        for base, window in [('26.04', ubuntu), ('testing', debian)]:
            listed = package_list(base, self.packages)
            self.assertEqual(set(listed), {'andromeda', 'andromeda-shell', 'andromeda-link-window'})
            self.assertEqual(listed['andromeda-link-window'].file, window)

    def test_empty_package_set(self):
        with self.assertRaisesRegex(ValueError, 'no packages'):
            package_list('arch', self.packages)

    def test_version_and_removal_audit(self):
        for base, binary, older, replacement in [('arch', 'vercmp', '1:99-1', 'old-name<2:1-1'),
                                                  ('testing', 'dpkg', '2:1.0~rc1-1', 'old-name (<< 2:1.0-1)')]:
            if not shutil.which(binary):
                continue
            with self.subTest(base=base):
                version = '2:1.0-1'
                before = {'andromeda-shell': older, 'old-name': older, 'andromeda-depth-model': '1-1'}
                after = {'andromeda-shell': version, 'andromeda-depth-model': '1-1'}
                candidates = {'andromeda-shell': Package(Path('shell'), version, (replacement,))}
                with redirect_stdout(StringIO()):
                    audit(base, before, after, candidates)
                with self.assertRaisesRegex(ValueError, 'removed without a replacement'):
                    audit(base, {**before, 'old-name': '2:4-1'}, after, candidates)
                with self.assertRaisesRegex(ValueError, 'removed without a replacement'):
                    audit(base, {**before, 'other': '1-1'}, after, candidates)
                with self.assertRaisesRegex(ValueError, 'expected .* installed'):
                    audit(base, before, {**after, 'andromeda-shell': older}, candidates)
                with self.assertRaisesRegex(ValueError, 'downgrade'):
                    audit(base, {**before, 'andromeda-shell': '3:1-1'}, after, candidates)
                with self.assertRaisesRegex(ValueError, 'installed without a candidate version'):
                    audit(base, before, {**after, 'andromeda-depth-model': '2-1'}, candidates)

    @unittest.skipUnless(all(map(shutil.which, ('gcc', 'ldd', 'readelf'))), 'gcc, ldd and readelf required')
    def test_elf_scan_includes_nonexecutables_and_reports_missing_library(self):
        unit = self.work / 'check.c'
        unit.write_text('int answer(void) { return 42; }\n')
        library = self.work / 'libcheck_fixture.so'
        sp.run(['gcc', '-shared', '-fPIC', unit, '-o', library], check=True)
        obj = self.work / 'check.o'
        sp.run(['gcc', '-c', unit, '-o', obj], check=True)
        unit.write_text('int answer(void); int main(void) { return answer() != 42; }\n')
        program = self.work / 'probe'
        sp.run(['gcc', unit, '-L', self.work, '-lcheck_fixture', '-Wl,-rpath,$ORIGIN', '-o', program], check=True)
        program.chmod(0o644)
        self.assertIsNone(elf_result(unit))
        self.assertTrue(elf_result(obj)[0])
        with redirect_stdout(StringIO()) as report:
            scan([unit, obj, program, library])
        self.assertIn('3 ELF files checked', report.getvalue())
        library.rename(self.work / 'moved.so')
        with redirect_stdout(StringIO()) as report, self.assertRaisesRegex(ValueError, 'unresolved ELF files: .*probe'):
            scan([program])
        self.assertIn('libcheck_fixture.so => not found', report.getvalue())

    def test_desktop_command_uses_main_entry_and_preserves_arguments(self):
        desktop = self.work / 'dev.andromeda.Document.desktop'
        desktop.write_text('[Desktop Entry]\nType=Application\nName=Document\nNoDisplay=true\n'
                           'Exec=andromeda-test "two words" %U %%\n[Desktop Action Other]\nExec=false\n')
        self.assertEqual(desktop_command(desktop), ['andromeda-test', 'two words', '%'])
        file = self.work / 'A photo.png'
        self.assertEqual(desktop_command(desktop, file), ['andromeda-test', 'two words', file.as_uri(), '%'])

    def test_error_log_checks_severity_and_loader_failures(self):
        log = self.work / 'app.log'
        log.write_text('10:00 [WRN] file not found\n10:01 [ERR] bad preference\n')
        file_error(log)
        for line in ('10:00 [\x1b[31mERR\x1b[0m] [loader] missing file view.ini',
                     '[ERROR module] /usr/lib/module.so: undefined symbol',
                     'test: symbol lookup error: libtest.so: undefined symbol: test'):
            log.write_text(line + '\n')
            with self.assertRaisesRegex(ValueError, 'app.log:'):
                file_error(log)


if __name__ == '__main__':
    unittest.main(verbosity=2)

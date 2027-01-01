import argparse
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path
import re
import subprocess as sp
import sys


@dataclass(frozen=True)
class Package:
    file: Path
    version: str
    replaces: tuple[str, ...]


def output(*args):
    return sp.check_output(args, text=True)


def package_list(base, directory, clean=False):
    packages = {}
    for path in sorted(directory.glob('*.pkg.tar.zst' if base == 'arch' else '*.deb')):
        if base == 'arch':
            fields = output('bsdtar', '-xOf', path, '.PKGINFO').splitlines()
            header = [line.split(' = ', 1) for line in fields if ' = ' in line]
            names = [value for key, value in header if key == 'pkgname']
            versions = [value for key, value in header if key == 'pkgver']
            replaces = tuple(value for key, value in header if key == 'replaces')
        else:
            fields = output('dpkg-deb', '-f', path, 'Package', 'Version', 'Replaces').splitlines()
            header = [line.split(': ', 1) for line in fields if ': ' in line]
            names = [value for key, value in header if key == 'Package']
            versions = [value for key, value in header if key == 'Version']
            replaces = tuple(value for key, value in header if key == 'Replaces')
        if len(names) != 1 or len(versions) != 1 or not names[0] or not versions[0]:
            raise ValueError(f'{path}: expected one package name and version')
        name = names[0]
        if name.endswith(('-debug', '-dbgsym')) or (clean and name in ('andromeda', 'andromeda-link', 'andromeda-link-window')):
            continue
        # The two Link window builds share a package name and version but link to different distro libraries.
        if base != 'arch' and name == 'andromeda-link-window':
            foreign = 'ubuntu' if base == 'testing' else 'debian'
            if path.name.startswith(f'andromeda-link-window-{foreign}_'):
                continue
        if name in packages:
            raise ValueError(f'{path}: duplicate package {name} (also {packages[name].file})')
        packages[name] = Package(path, versions[0], replaces)
    if not packages:
        raise ValueError(f'{directory}: no packages for {base}')
    return packages


def installed(base):
    if base == 'arch':
        return dict(line.split() for line in output('pacman', '-Q').splitlines())
    rows = (line.split('\t') for line in output(
        'dpkg-query', '-W', '-f=${db:Status-Abbrev}\t${binary:Package}\t${Version}\\n'
    ).splitlines())
    return {name: version for status, name, version in rows if status[1] == 'i'}


def andromeda(name):
    return name == 'andromeda' or name.startswith(('andromeda-', 'xdg-desktop-portal-andromeda'))


def version_order(base, left, right):
    if base == 'arch':
        return int(output('vercmp', left, right))
    for relation, order in [('lt', -1), ('gt', 1)]:
        result = sp.run(['dpkg', '--compare-versions', left, relation, right], check=False)
        if result.returncode == 0:
            return order
        if result.returncode != 1:
            result.check_returncode()
    return 0


def replaced(base, name, version, candidates):
    for entry in candidates.values():
        for relation in ','.join(entry.replaces).split(','):
            if not relation.strip():
                continue
            match = re.fullmatch(r'\s*([\w.+-]+)(?:\s*\(?\s*(<<|<=|>=|>>|[=<>])\s*([^\s)]+)\)?)?\s*', relation)
            if not match:
                raise ValueError(f'{entry.file}: invalid Replaces entry {relation!r}')
            target, op, limit = match.groups()
            if target != name.split(':')[0]:
                continue
            if not op or version_order(base, version, limit) in {
                '<<': (-1,), '<': (-1,), '<=': (-1, 0), '=': (0,), '>=': (0, 1), '>': (1,), '>>': (1,),
            }[op]:
                return True
    return False


def audit(base, before, after, candidates):
    for name, version in before.items():
        if name not in after and not replaced(base, name, version, candidates):
            raise ValueError(f'{name} {version} was removed without a replacement in the new packages')
    for name, package in candidates.items():
        if after.get(name) != package.version:
            raise ValueError(f'{name}: expected {package.version}, installed {after.get(name, "nothing")}')
        if name in before and version_order(base, before[name], package.version) > 0:
            raise ValueError(f'{name}: downgrade from {before[name]} to {package.version}')
    for name in filter(andromeda, after):
        if name in candidates:
            continue
        if name in ('andromeda-link', 'andromeda-link-window', 'andromeda-depth-model', 'andromeda-picture-text-models') and after[name] == before.get(name):
            print(f'{name} {after[name]}: signed baseline, no artifact in this run')
            continue
        raise ValueError(f'{name} {after[name]}: installed without a candidate version')


def owned_files(base, packages):
    for name in sorted(packages):
        listing = output('pacman', '-Qlq', name) if base == 'arch' else output('dpkg-query', '-L', name)
        yield from ((Path(line), name) for line in listing.splitlines() if line.startswith('/'))


def elf_result(path):
    if not path.is_file():
        return None
    with path.open('rb') as binary:
        if binary.read(4) != b'\x7fELF':
            return None
    result = sp.run(['ldd', path], text=True, stdout=sp.PIPE, stderr=sp.STDOUT, timeout=30)
    if 'not found' in result.stdout or 'undefined symbol' in result.stdout:
        return False, result.stdout
    if result.returncode == 0:
        return True, result.stdout
    headers = output('readelf', '-lW', '-dW', path)
    if not re.search(r'^\s+(?:INTERP|DYNAMIC)\s', headers, re.MULTILINE) and '(NEEDED)' not in headers:
        return True, result.stdout
    return False, result.stdout


def scan(paths):
    paths = sorted(set(paths))
    failures, count = [], 0
    with ThreadPoolExecutor(max_workers=4) as workers:
        for path, result in zip(paths, workers.map(elf_result, paths)):
            if result is None:
                continue
            ok, log = result
            count += 1
            print(f'{path}\n{log}', end='' if log.endswith('\n') else '\n')
            if not ok:
                failures.append(str(path))
    if failures or not count:
        raise ValueError('unresolved ELF files: ' + (', '.join(failures) if failures else 'no installed ELF files found'))
    print(f'{count} ELF files checked')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('base', choices=['arch', '26.04', 'mint', 'pop', 'testing'])
    parser.add_argument('action', choices=['list', 'snapshot', 'audit', 'scan'])
    parser.add_argument('--directory', type=Path, default=Path('/packages'))
    parser.add_argument('--before', type=Path)
    parser.add_argument('--clean', action='store_true')
    args = parser.parse_args()
    if args.action == 'list':
        for name, package in package_list(args.base, args.directory, args.clean).items():
            print(f'{name}\t{package.file}')
    elif args.action == 'snapshot':
        for name, version in sorted(installed(args.base).items()):
            print(f'{name}\t{version}')
    elif args.action == 'audit':
        before = dict(line.split('\t') for line in args.before.read_text().splitlines())
        audit(args.base, before, installed(args.base), package_list(args.base, args.directory, args.clean))
    else:
        candidates = package_list(args.base, args.directory, args.clean)
        # droiduin's packaging checks its own libraries; ldd on one of its Java runtime's misses what the runtime loads.
        owners = (set(candidates) | set(filter(andromeda, installed(args.base)))) - {'droiduin'}
        scan(path for path, _ in owned_files(args.base, owners))


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, sp.SubprocessError) as error:
        sys.exit(str(error))

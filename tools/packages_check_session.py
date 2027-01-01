import argparse
import configparser
from contextlib import ExitStack, contextmanager
import json
import math
import os
from pathlib import Path
import pwd
import re
import shlex
import shutil
import signal
import struct
import subprocess as sp
import sys
import tempfile
import time
import zlib

from packages_check import andromeda, installed, owned_files, version_order


ROOT = Path(__file__).resolve().parents[1]
WAIT = ROOT / 'tools/wait.sh'
ANSI = re.compile(r'\x1b\[[0-9;]*m')
LOAD_FAILURE = re.compile(
    r'error while loading shared libraries|symbol lookup error|segmentation fault|fatal signal|'
    r'(?:\[ERR(?:OR)?\b|\bERROR:|^<3>).*'
    r'(?:no such file|not found|undefined symbol|unresolved symbol|missing.*(?:file|symbol)|'
    r'(?:file|symbol).*missing|cannot open shared object)', re.IGNORECASE,
)


def file_error(log):
    for line in log.read_text(errors='replace').splitlines():
        if LOAD_FAILURE.search(ANSI.sub('', line)):
            raise ValueError(f'{log}: {line}')


def deadline():
    return time.monotonic() + 30


def remaining(end):
    seconds = end - time.monotonic()
    if seconds <= 0:
        raise TimeoutError('30-second program deadline expired')
    return seconds


def await_fact(*args, end, env=None):
    sp.run([WAIT, *args, '--timeout', str(math.ceil(remaining(end)))], env=env, check=True)
    remaining(end)


def desktop_command(path, document=None):
    config = configparser.ConfigParser(interpolation=None, delimiters=('=',), strict=False)
    config.optionxform = str
    config.read_string(path.read_text())
    entry = config['Desktop Entry']
    if entry.get('Type') != 'Application' or entry.get('Hidden') == 'true':
        return []
    raw = re.sub(r'\\([sntr\\])', lambda match: {'s': ' ', 'n': '\n', 't': '\t', 'r': '\r', '\\': '\\'}[match[1]], entry['Exec'])
    args = []
    for word in shlex.split(raw):
        if word in ('%f', '%F', '%u', '%U'):
            if document:
                args.append(document.as_uri() if word.lower() == '%u' else str(document))
        elif word == '%i':
            if entry.get('Icon'):
                args.extend(['--icon', entry['Icon']])
        else:
            args.append(re.sub(r'%.', lambda match: {
                '%%': '%', '%k': str(path), '%c': entry.get('Name', path.stem),
            }[match[0]], word))
    if not args:
        raise ValueError(f'{path}: empty Exec command')
    return args


def sample_png(path):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))

    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 1, 1, 8, 2, 0, 0, 0))
                     + chunk(b'IDAT', zlib.compress(b'\0\x30\x50\x80')) + chunk(b'IEND', b''))


class Session:
    def __init__(self, runtime, logs):
        self.runtime = runtime
        self.logs = logs
        self.logs.mkdir()
        user = pwd.getpwnam('package-check')
        groups = sorted(set([user.pw_gid, *filter(None, os.getgroups())]))
        self.as_user = ['setpriv', '--reuid', str(user.pw_uid), '--regid', str(user.pw_gid),
                        '--groups', ','.join(map(str, groups)), '--']
        home = runtime / 'home'
        config = home / '.config/andromeda/shell'
        config.mkdir(parents=True)
        (config / 'config.toml').write_text('[plugins]\nauto_update = "none"\n[shell]\nsetup_wizard_enabled = false\n'
                                           '[shell.greeter_sync]\nauto_sync = false\n')
        (runtime / 'andromeda.toml').write_text('[general]\nautostart = []\n')
        self.sample = home / 'sample.png'
        sample_png(self.sample)
        for path in [runtime, *runtime.rglob('*')]:
            os.chown(path, user.pw_uid, user.pw_gid)
        self.env = {**os.environ, 'HOME': str(home), 'USER': user.pw_name, 'LOGNAME': user.pw_name,
                    'XDG_RUNTIME_DIR': str(runtime), 'XDG_STATE_HOME': str(home / '.local/state'),
                    'XDG_CONFIG_HOME': str(home / '.config'), 'XDG_CURRENT_DESKTOP': 'andromeda',
                    'XDG_SESSION_TYPE': 'wayland', 'DISPLAY': '', 'WAYLAND_DISPLAY': 'wayland-0',
                    'ANDROMEDA_SOCKET': str(runtime / 'andromeda-wayland-0.sock'),
                    'ANDROMEDA': '/usr/bin/andromeda', 'CI': '1', 'ANDROMEDA_LOG_PRIVATE': '1',
                    'WLR_RENDERER_FORCE_SOFTWARE': '1', 'LIBGL_ALWAYS_SOFTWARE': '1', 'LP_NUM_THREADS': '2'}

    @contextmanager
    def program(self, name, args, *, root=False, term=False, end=None, extra_env=None):
        log = self.logs / f'{name}.log'
        with log.open('wb') as stream:
            command = args if root else [*self.as_user, *args]
            process = sp.Popen(command, env={**self.env, **(extra_env or {})}, stdout=stream, stderr=sp.STDOUT,
                               start_new_session=True)
            try:
                yield process, log
            finally:
                running = process.poll() is None
                if running:
                    os.killpg(process.pid, signal.SIGTERM)
                try:
                    timeout = min(5, max(0, end - time.monotonic())) if end is not None else 5
                    status = process.wait(timeout=timeout)
                except sp.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait()
                    raise TimeoutError(f'{name}: did not stop within its deadline ({log})') from None
                finally:
                    file_error(log)
                if status != 0 and not (term and running and status == -signal.SIGTERM):
                    raise ValueError(f'{name}: exit {status} ({log})')

    def command(self, *args, end, log=None, capture=False):
        with log.open('ab') if log else open(os.devnull, 'wb') as stream:
            result = sp.run([*self.as_user, *args], env=self.env, check=True, timeout=remaining(end), text=True,
                            stdout=sp.PIPE if capture else stream, stderr=stream)
        return result.stdout

    def boot(self, stack):
        address = self.runtime / 'bus.address'
        end = deadline()
        stack.enter_context(self.program('bus', ['bash', '-c', 'exec dbus-daemon --nofork --nopidfile '
                                                  '--config-file="$1" --print-address=3 3> "$2"', '_',
                                                  ROOT / 'tests/e2e/private-bus.conf', address], term=True))
        await_fact('--file', address, end=end)
        self.env['DBUS_SESSION_BUS_ADDRESS'] = self.env['DBUS_SYSTEM_BUS_ADDRESS'] = address.read_text().strip()
        end = deadline()
        compositor, log = stack.enter_context(self.program('compositor', [
            'bash', '-c', 'source "$1"; headless_compositor "$2" 1 "$3" "XDG_STATE_HOME=$XDG_STATE_HOME"', '_',
            ROOT / 'tests/headless.sh', self.runtime, self.runtime / 'andromeda.toml',
        ]))
        await_fact('--log', log, '--match', 'IPC listening on', end=end)
        self.command('andromeda', 'outputs', '--json', end=end, log=log)
        end = deadline()
        shell, log = stack.enter_context(self.program('shell', ['andromeda-shell']))
        await_fact('--log', log, '--match', 'IPC socket at', end=end)
        self.command('andromeda-shell', 'msg', 'status', end=end, log=log)
        with self.program('shell-layers', ['andromeda', 'subscribe', 'layers'], term=True, end=end) as (_, layers):
            bar = '"mapped":true,("margin":[{][^{}]*[}],)?"namespace":"andromeda-bar[^"{}]*"'
            await_fact('--log', layers, '--match', bar + f'[^}}]*"pid":{shell.pid}([,}}])', end=end)
        return compositor, shell

    def wait_bus(self, name, end, system=False):
        args = ['--dbus', name]
        if system:
            args.append('--system')
        await_fact(*args, end=end, env=self.env)

    def mapped(self, events, end, *, pid=None, app_id=None):
        token = f'"pid":{pid}([,}}])' if pid is not None else f'"app_id":"{re.escape(app_id)}"'
        await_fact('--log', events, '--match', token, end=end)
        windows = json.loads(self.command('andromeda', 'windows', '--json', end=end, log=events, capture=True))
        mapped = [window for window in windows if window.get('pid' if pid is not None else 'app_id') == (pid if pid is not None else app_id)]
        if not mapped:
            raise ValueError(f'window did not stay mapped ({events})')
        return mapped

    def shell_window(self, path, events, end, app_id=None):
        log = self.logs / f'{path.stem}.log'
        args = desktop_command(path, self.sample if app_id else None)
        try:
            self.command(*args, end=end, log=log)
        except sp.CalledProcessError:
            # Drawing the first frame without a GPU can outlast the reply limit; the window is the proof.
            if 'no reply within' not in log.read_text(errors='replace'):
                raise
        windows = self.mapped(events, end, app_id=app_id or path.stem)
        for window in windows:
            self.command('andromeda', 'msg', f'window-close:{window["id"]}', end=end, log=log)
        file_error(log)
        print(f'{path.stem}: mapped and close requested', flush=True)

    def app(self, path, args, events):
        end = deadline()
        with self.program(path.stem, args, end=end) as (process, log):
            self.mapped(events, end, pid=process.pid)
            if process.poll() is not None:
                raise ValueError(f'{path.stem}: exited before shutdown ({log})')
        print(f'{path.stem}: started and exited cleanly', flush=True)

    def markup(self, path, args, events, annotator):
        end = deadline()
        # Markup releases its bus name when it starts without a picture.
        with self.program('markup-bus', ['stdbuf', '-oL', 'gdbus', 'monitor', '--session', '--dest', path.stem],
                          term=True, end=end) as (_, log):
            await_fact('--log', log, '--match', 'does not have an owner', end=end)
            launch = self.logs / f'{path.stem}.log'
            self.command(*args, end=end, log=launch)
            await_fact('--log', log, '--match', 'is owned by', end=end)
            file_error(launch)
        print(f'{path.stem}: owned its bus name and exited cleanly', flush=True)
        if annotator:
            end = deadline()
            service = configparser.ConfigParser(interpolation=None)
            service.read_string((Path('/usr/share/dbus-1/services') / f'{path.stem}.service').read_text())
            command = shlex.split(service['D-BUS Service']['Exec'])
            with self.program('markup-activation', command, end=end) as (process, _):
                self.wait_bus(path.stem, end)
                self.shell_window(annotator, events, end, app_id=path.stem)
                process.wait(timeout=remaining(end))  # it ends with its last window

    def smoke(self, stack, files, events):
        end = deadline()
        system = next(path for path in files if path.name == 'andromeda-system' and path.is_file())
        state = self.runtime / 'system-state'
        state.mkdir()
        stack.enter_context(self.program('system', [system], root=True, extra_env={
            'STATE_DIRECTORY': str(state), 'ANDROMEDA_SYSTEM_TEST': '1',
        }))
        self.wait_bus('org.andromeda.System1', end, system=True)
        end = deadline()
        appd = next(path for path in files if path.name == 'andromeda-appd' and path.is_file())
        _, log = stack.enter_context(self.program('appd', [appd], term=True))
        await_fact('--log', log, '--match', 'zygote: appd ready', end=end)

        apps = sorted(path for path in files if path.parent == Path('/usr/share/applications') and path.suffix == '.desktop')
        if not apps:
            raise ValueError('no installed Andromeda desktop entries')
        annotator = next((path for path in apps if path.stem == 'dev.andromeda.Annotator'), None)
        for path in apps:
            if path == annotator:
                continue
            args = desktop_command(path, self.sample if path.stem in ('dev.andromeda.Photos', 'andromeda-preview') else None)
            if not args:
                print(f'{path.stem}: desktop entry is disabled or is not an application', flush=True)
                continue
            if path.stem in ('dev.andromeda.Activity', 'dev.andromeda.Settings'):
                self.shell_window(path, events, deadline())
            elif path.stem == 'dev.andromeda.Markup':
                self.markup(path, args, events, annotator)
            else:
                self.app(path, args, events)
        if annotator and not any(path.stem == 'dev.andromeda.Markup' for path in apps):
            raise ValueError('the Annotator desktop entry needs the installed Markup app')
        for name, reason in {
            'greetd': 'requires a login seat and virtual terminal',
            'andromeda-greeter-session': 'requires a greetd login on a seat',
            'start-andromeda': 'requires the real login and systemd user session',
            'andromeda-audio-park': 'requires the systemd user session and audio devices',
        }.items():
            if any(path.name == name for path in files):
                print(f'CONTAINER LIMIT: {name}: {reason}', flush=True)

    def mixed(self, base, files, old, events):
        end = deadline()
        self.command('andromeda', 'outputs', '--json', end=end, log=self.logs / 'compositor-reply.log')
        self.command('andromeda-shell', 'msg', 'status', end=end, log=self.logs / 'shell-reply.log')
        if any(process.poll() is not None for process in old):
            raise ValueError('original compositor or shell exited during the update')
        before = dict(line.split('\t') for line in (self.logs.parent / 'before-versions.tsv').read_text().splitlines())
        after = installed(base)
        for path in sorted(files, key=lambda path: (path.stem != 'dev.andromeda.Calculator', path)):
            owner = files[path]
            if (path.parent == Path('/usr/share/applications') and path.suffix == '.desktop' and
                owner in before and version_order(base, before[owner], after[owner]) < 0 and
                path.stem not in ('dev.andromeda.Markup', 'dev.andromeda.Annotator', 'dev.andromeda.Activity', 'dev.andromeda.Settings')):
                args = desktop_command(path, self.sample if path.stem in ('dev.andromeda.Photos', 'andromeda-preview') else None)
                if args and Path(args[0]).name.startswith('andromeda-'):
                    found = Path(shutil.which(args[0]) or args[0])
                    executable = found.parent.resolve() / found.name  # Arch: /usr/sbin is /usr/bin
                    if files.get(executable) == owner:
                        print(f'{owner}: {before[owner]} -> {after[owner]} in original session', flush=True)
                        self.app(path, args, events)
                        if any(process.poll() is not None for process in old):
                            raise ValueError('original compositor or shell exited while opening the upgraded app')
                        return
        raise ValueError('no installed app was upgraded and can prove a mixed-version launch')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('base')
    parser.add_argument('logs', type=Path)
    parser.add_argument('--upgrade', type=Path)
    args = parser.parse_args()

    def interrupt(_number, _frame):
        raise SystemExit(1)

    signal.signal(signal.SIGTERM, interrupt)
    with tempfile.TemporaryDirectory(prefix='pkg-check-') as directory:
        session = Session(Path(directory), args.logs)
        try:
            with ExitStack() as stack:
                old = session.boot(stack)
                if args.upgrade:
                    (args.upgrade / 'old-ready').write_text('ready\n')
                    await_fact('--file', args.upgrade / 'updated', end=time.monotonic() + 360)
                files = dict(owned_files(args.base, filter(andromeda, installed(args.base))))
                _, events = stack.enter_context(session.program('windows', ['andromeda', 'subscribe', 'windows'], term=True))
                if args.upgrade:
                    session.mixed(args.base, files, old, events)
                else:
                    session.smoke(stack, files, events)
                if any(process.poll() is not None for process in old):
                    raise ValueError('compositor or shell exited before the session ended')
        except (OSError, ValueError, KeyError, StopIteration, sp.SubprocessError, SystemExit) as error:
            print(f'{args.logs}: {error}', file=sys.stderr)
            for log in sorted(args.logs.glob('*.log')):
                print(f'--- {log}\n' + '\n'.join(log.read_text(errors='replace').splitlines()[-24:]), file=sys.stderr)
            sys.exit(1)


if __name__ == '__main__':
    main()

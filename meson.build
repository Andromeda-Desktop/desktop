project('andromeda-desktop', ['c', 'cpp'], meson_version: '>=1.1')

# Shell owns the theme and calculator defaults; Files enables libdesk before Preview asks for the static dependency.
shell = subproject('shell')
files_app = subproject('files')
subproject('terminal')
subproject('player')

# Build-tree dlopen calls find these modules below the launcher in standalone builds.
fs = import('fs')
preview = subproject('andromeda-preview')
foreach module : [
  [shell.get_variable('noctalia_exe'), 'andromeda-services', shell.get_variable('noctalia_calc_module')],
  [files_app.get_variable('files_exe'), 'andromeda-preview', preview.get_variable('preview_audio_module')],
]
  dir = fs.parent(module[0].full_path()) / 'subprojects' / module[1]
  binary = module[2].full_path()
  run_command('mkdir', '-p', dir, check: true)
  run_command('ln', '-sfn', binary, dir / fs.name(binary), check: true)
endforeach

foreach app : ['calculator', 'editor', 'markup', 'notes', 'store', 'time', 'viewer', 'wallpaper']
  subproject(app)
endforeach
subproject('portal')

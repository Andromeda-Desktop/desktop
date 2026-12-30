# The defaults each project sets for itself; subprojects that set none, the editor's grammars, inherit these.
project('andromeda-desktop', ['c', 'cpp'], meson_version: '>=1.1',
  default_options: ['warning_level=0', 'b_ndebug=if-release'])

parts = get_option('parts')
first_app = 'files'
early_apps = ['terminal', 'player']

# Shell owns the theme and calculator defaults; Files enables libdesk before Preview asks for the static dependency.
if 'shell' in parts
  shell = subproject('shell')
endif
if first_app in parts
  files_app = subproject(first_app)
endif
foreach app : early_apps
  if app in parts
    subproject(app)
  endif
endforeach

# Build-tree dlopen calls find these modules below the launcher in standalone builds.
fs = import('fs')
modules = []
if 'shell' in parts
  modules += [[shell.get_variable('noctalia_exe'), 'andromeda-services', shell.get_variable('noctalia_calc_module')]]
endif
if first_app in parts
  preview = subproject('andromeda-preview')
  modules += [[files_app.get_variable('files_exe'), 'andromeda-preview', preview.get_variable('preview_audio_module')]]
endif
foreach module : modules
  dir = fs.parent(module[0].full_path()) / 'subprojects' / module[1]
  binary = module[2].full_path()
  run_command('mkdir', '-p', dir, check: true)
  run_command('ln', '-sfn', binary, dir / fs.name(binary), check: true)
endforeach

foreach app : ['calculator', 'editor', 'markup', 'notes', 'store', 'time', 'viewer', 'wallpaper', 'portal']
  if app in parts
    subproject(app)
  endif
endforeach

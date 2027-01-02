project('water', ['c', 'cpp'], default_options: ['cpp_std=c++23'])

kit = subproject('andromeda-app-kit',
  default_options: ['shared_app_lib=true'])
executable('water', 'main.cpp',
  dependencies: kit.get_variable('desk_app_shared_dep'))

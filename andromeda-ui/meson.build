project('andromeda-ui', ['c', 'cpp'],
  version: '0.1.0',
  meson_version: '>=1.1',
  default_options: [
    'cpp_std=c++23',
    'cpp_extensions=false',
    'warning_level=0',
    'b_ndebug=if-release',
  ],
)

# With dev_tokens, tokens are writable globals so the shell can reload them live (ANDROMEDA_DEV_TOKENS).
_tokens_runtime = get_option('dev_tokens') ? ['-DTOKENS_RUNTIME'] : []
add_project_arguments(_tokens_runtime, language: 'cpp')

cc  = meson.get_compiler('c')
cpp = meson.get_compiler('cpp')

# Same standard-library settings as the shell: both link one archive, so the flags must match.
is_libcxx = cpp.get_define('_LIBCPP_VERSION', prefix: '#include <version>') != ''
if is_libcxx
  add_project_arguments('-fexperimental-library', language: 'cpp')
  add_project_link_arguments('-lc++experimental', language: 'cpp')
endif
if get_option('buildtype') != 'release'
  if is_libcxx
    # Meson sets its own libc++ hardening mode first.
    add_project_arguments('-U_LIBCPP_HARDENING_MODE', '-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE',
                          language: 'cpp')
  else
    add_project_arguments('-D_GLIBCXX_ASSERTIONS', language: 'cpp')
  endif
endif
if get_option('buildtype') in ['release', 'plain']
  add_project_arguments('-ffunction-sections', '-fdata-sections', language: ['c', 'cpp'])
endif

is_wayland = get_option('platform') == 'wayland'
is_macos = get_option('platform') == 'macos'
is_win32 = get_option('platform') == 'win32'

_warning_args = ['-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wpedantic', '-Wconversion', '-Wshadow', '-Werror=return-type']
# The event loop core (DeferredCall, timers, PollLoop) and the log and file writer it needs: every platform.
_loop_sources = files(
  'protocols/async_file_writer.cpp',
  'protocols/log.cpp',
  'src/calendar/bikram_sambat.cpp',
  'src/core/deferred_call.cpp',
  'src/core/fd_watch.cpp',
  'src/core/log_platform.cpp',
  'src/core/poll_loop.cpp',
  'src/core/poll_schedule.cpp',
  'src/core/shown_timer.cpp',
  'src/core/timer_manager.cpp',
)
# '.' adds the source root and the build root, where the generated headers land.
_desk_ui_inc = [
  include_directories('src'),
  include_directories('.'),
  include_directories('third_party/wuffs', is_system: true),
]
# Public generated headers are included relative to this root, including tokens/*.h.
desk_ui_generated_include_root = meson.current_build_dir()
desk_ui_assets_dir = meson.current_source_dir() / 'assets'
desk_ui_themes_dir = meson.current_source_dir() / 'themes'
# The meson sandbox lets another project name these files only as File objects from here.
desk_ui_asset_desktop_entries = files(
  'assets/dev.andromeda.Settings.desktop',
  'assets/dev.andromeda.Annotator.desktop',
  'assets/dev.andromeda.Activity.desktop',
)
desk_ui_asset_app_icons = files(
  'assets/andromeda.svg',
  'assets/dev.andromeda.Settings.svg',
  'assets/dev.andromeda.Activity.svg',
  'assets/dev.andromeda.Agent.svg',
)

# Windows builds only the event loop core and its tests.
if is_win32
  add_project_arguments('-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-D_WIN32_WINNT=0x0A00', language: 'cpp')
  desk_ui_lib = static_library('desk_ui',
    sources: _loop_sources + files('protocols/os_windows.cpp', 'src/core/sys/sys_windows.cpp'),
    include_directories: _desk_ui_inc,
    cpp_args: _warning_args,
  )
  desk_ui_dep = declare_dependency(link_with: desk_ui_lib, include_directories: _desk_ui_inc,
    compile_args: _tokens_runtime)
  if not meson.is_subproject()
    test('poll_schedule', executable('poll_schedule_test', 'tests/poll_schedule_test.cpp', dependencies: desk_ui_dep))
    test('poll_loop', executable('poll_loop_test', 'tests/poll_loop_test.cpp', dependencies: desk_ui_dep))
  endif
  subdir_done()
endif

if is_wayland
  egl_dep = dependency('egl', required: false)
  if not egl_dep.found()
    egl_dep = dependency('wayland-egl', required: false)
  endif
  if not egl_dep.found()
    egl_dep = dependency('epoxy')
  endif
  gles2_dep = dependency('glesv2', required: false)
  if not gles2_dep.found()
    gles2_dep = dependency('epoxy')
  endif
elif is_macos
  egl_dep = dependency('egl')
  gles2_dep = dependency('glesv2')
endif

foreach _h : ['stb/stb_image_resize2.h', 'stb/stb_image_write.h']
  if not cc.has_header(_h)
    error(_h + ' not found')
  endif
endforeach

_system_deps = [
  dependency('freetype2'),
  dependency('fontconfig'),
  dependency('cairo'),
  dependency('cairo-ft'),
  dependency('pango', version: '>=1.50'),
  dependency('pangocairo'),
  dependency('pangoft2'),
  dependency('harfbuzz'),
  dependency('fribidi'),
  dependency('librsvg-2.0'),
  dependency('xkbcommon'),
  dependency('glib-2.0'),
  dependency('gobject-2.0'),
  dependency('gio-2.0'),
  dependency('gio-unix-2.0'), # GDesktopAppInfo: app icons by desktop id (ui/app_icon.cpp)
  dependency('nlohmann_json'),
  dependency('tomlplusplus').partial_dependency(includes: true), # header-only: no library to link
  dependency('zlib'),
  cpp.find_library('dl', required: false),
]
# Load on first use on Linux (core/lazy_library.h); other platforms link them. Each entry: dependency, library name,
# LAZY_SONAME_<macro> that carries the soname of the library this build links against.
_lazy_deps = [
  [dependency('md4c'), 'md4c', 'MD4C'],
  [dependency('libwebp'), 'webp', 'WEBP'],
  [dependency('libwebpdemux'), 'webpdemux', 'WEBPDEMUX'],
  [dependency('libjxl'), 'jxl', 'JXL'],
  [dependency('libjxl_threads'), 'jxl_threads', 'JXL_THREADS'],
]
_lazy_sonames = []
foreach _l : _lazy_deps
  if host_machine.system() == 'linux'
    _system_deps += _l[0].partial_dependency(compile_args: true, includes: true)
    _lazy_path = run_command(cpp.cmd_array(), '-print-file-name=lib' + _l[1] + '.so', check: true).stdout().strip()
    _lazy_soname = run_command(find_program('readelf'), '-d', _lazy_path, check: true, env: {'LC_ALL': 'C'}).stdout()
    _lazy_soname = _lazy_soname.split('Library soname: [')[1].split(']')[0]
    _system_deps += declare_dependency(compile_args: '-DLAZY_SONAME_@0@="@1@"'.format(_l[2], _lazy_soname))
    _lazy_sonames += _lazy_soname
  else
    _system_deps += _l[0]
  endif
endforeach
# debian/lazy-depends.sh turns this list into package dependencies: dpkg-shlibdeps sees only linked libraries.
configure_file(output: 'lazy-sonames.txt', command: ['printf', '%s\\n'] + _lazy_sonames, capture: true)
if is_wayland
  _system_deps += [dependency('wayland-client'), dependency('wayland-egl'), dependency('sdbus-c++')]
elif is_macos
  add_languages('objcpp', native: false)
  _system_deps += dependency('appleframeworks', modules: ['AppKit', 'QuartzCore', 'UniformTypeIdentifiers'])
endif
_system_deps += [egl_dep, gles2_dep]

_protocol_sources = []
_protocol_headers = []
# ── Wayland client protocols the toolkit binds ────────────────────────────────
if is_wayland
wayland_scanner    = find_program('wayland-scanner')
wayland_protos_dir = dependency('wayland-protocols').get_variable('pkgdatadir')

foreach _p : [
  ['xdg-output-unstable-v1', wayland_protos_dir / 'unstable/xdg-output/xdg-output-unstable-v1.xml'],
  ['xdg-shell', wayland_protos_dir / 'stable/xdg-shell/xdg-shell.xml'],
  ['xdg-activation-v1', wayland_protos_dir / 'staging/xdg-activation/xdg-activation-v1.xml'],
  ['xdg-system-bell-v1', wayland_protos_dir / 'staging/xdg-system-bell/xdg-system-bell-v1.xml'],
  ['xdg-toplevel-tag-v1', wayland_protos_dir / 'staging/xdg-toplevel-tag/xdg-toplevel-tag-v1.xml'],
  ['xdg-decoration-unstable-v1', wayland_protos_dir / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml'],
  ['ext-idle-notify-v1', wayland_protos_dir / 'staging/ext-idle-notify/ext-idle-notify-v1.xml'],
  ['ext-background-effect-v1', wayland_protos_dir / 'staging/ext-background-effect/ext-background-effect-v1.xml'],
  ['fractional-scale-v1', wayland_protos_dir / 'staging/fractional-scale/fractional-scale-v1.xml'],
  ['viewporter', wayland_protos_dir / 'stable/viewporter/viewporter.xml'],
  ['single-pixel-buffer-v1', wayland_protos_dir / 'staging/single-pixel-buffer/single-pixel-buffer-v1.xml'],
  ['pointer-gestures-unstable-v1', wayland_protos_dir / 'unstable/pointer-gestures/pointer-gestures-unstable-v1.xml'],
  ['presentation-time', wayland_protos_dir / 'stable/presentation-time/presentation-time.xml'],
  ['idle-inhibit-unstable-v1', wayland_protos_dir / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml'],
  ['keyboard-shortcuts-inhibit-unstable-v1', wayland_protos_dir / 'unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml'],
  ['text-input-unstable-v3', 'protocols/text-input-unstable-v3.xml'],
  ['cursor-shape-v1', 'protocols/cursor-shape-v1.xml'],
  ['hyprland-focus-grab-v1', 'protocols/hyprland-focus-grab-v1.xml'],
  ['wlr-output-management-unstable-v1', 'protocols/wlr-output-management-unstable-v1.xml'],
  ['dsk-surface-v1', 'protocols/dsk-surface-v1.xml'],
  ['dsk-app-menu-v1', 'protocols/dsk-app-menu-v1.xml'],
  ['xdg-foreign-unstable-v2', wayland_protos_dir / 'unstable/xdg-foreign/xdg-foreign-unstable-v2.xml'],
  ['primary-selection-unstable-v1', wayland_protos_dir / 'unstable/primary-selection/primary-selection-unstable-v1.xml'],
]
  _h = custom_target(_p[0] + '-client-header',
    input: _p[1],
    output: _p[0] + '-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  # public-code: apps that link the shared libdesk bind these interfaces from it.
  _protocol_sources += custom_target(_p[0] + '-client-source',
    input: _p[1],
    output: _p[0] + '-client-protocol.c',
    command: [wayland_scanner, 'public-code', '@INPUT@', '@OUTPUT@'],
    depends: _h,
  )
  _protocol_headers += _h
endforeach

# 'namespace' is a C++ keyword: rename it in the generated header only.
_wlr_ls_xml = 'protocols/wlr-layer-shell-unstable-v1.xml'
_wlr_ls_h = custom_target('wlr-layer-shell-unstable-v1-client-header',
  input: _wlr_ls_xml,
  output: 'wlr-layer-shell-unstable-v1-client-protocol.h',
  command: [
    'sh', '-c', '"$1" client-header "$2" "$3" && sed -i s/namespace/name_space/g "$3"',
    '_', wayland_scanner.full_path(), '@INPUT@', '@OUTPUT@',
  ],
)
_protocol_sources += custom_target('wlr-layer-shell-unstable-v1-client-source',
  input: _wlr_ls_xml,
  output: 'wlr-layer-shell-unstable-v1-client-protocol.c',
  command: [wayland_scanner, 'public-code', '@INPUT@', '@OUTPUT@'],
  depends: _wlr_ls_h,
)
_protocol_headers += _wlr_ls_h
endif

_protocol_headers += custom_target('tabler-glyphs-header',
  input: ['protocols/gen-tabler-glyphs.py', 'data/tabler.json'],
  output: 'tabler_glyphs.h',
  command: [find_program('python3'), '@INPUT0@', '@INPUT1@', '@OUTPUT@'],
)

_protocol_headers += custom_target('symbols-header',
  input: ['protocols/gen-symbols.py', 'data/symbols.toml', 'data/tabler.json'],
  output: 'symbols.h',
  command: [find_program('python3'), '@INPUT0@', '@INPUT1@', '@INPUT2@', '@OUTPUT@'],
)

_tokens_input = files('protocols/gen-design-tokens.py', 'protocols/design-tokens.toml', 'protocols/theme-vocabulary.toml')
_protocol_headers += custom_target('design-tokens-header',
  input: _tokens_input,
  output: ['design_tokens.h', 'design_token_slots.h'],
  command: [find_program('python3'), '@INPUT0@', '@INPUT1@', '@INPUT2@', '--split', '@OUTPUT@'],
)
subdir('tokens')
_protocol_sources += custom_target('design-token-slots',
  input: _tokens_input,
  output: 'design_token_slots.cpp',
  command: [find_program('python3'), '@INPUT0@', '@INPUT1@', '@INPUT2@', '--split', '@OUTPUT@'],
)

if get_option('install_toolkit_themes')
  subdir('data/themes')
endif

# ── Library ───────────────────────────────────────────────────────────────────
_desk_ui_sources = _loop_sources + files(
  'src/core/blocking_pool.cpp',
  'src/core/clamp.cpp',
  'src/core/freedesktop_key_file.cpp',
  'src/core/files/directory_scanner.cpp',
  'src/core/files/file_info.cpp',
  'src/core/files/file_watcher.cpp',
  'src/core/files/media_info.cpp',
  'src/core/files/volumes.cpp',
  'src/core/files/file_model.cpp',
  'src/core/files/resource_paths.cpp',
  'src/core/files/wallpaper_library.cpp',
  'src/core/files/wallpaper_scanner.cpp',
  'src/core/input/keybind_matcher.cpp',
  'src/core/input/key_chord.cpp',
  'src/core/memory_pressure_poll_source.cpp',
  'src/core/process/process_fds.cpp',
  'src/core/ui_phase.cpp',
  'src/i18n/i18n_service.cpp',
  'src/i18n/language_tag.cpp',
  'src/motion/desk_motion.cpp',
  'src/platform/popup_place.cpp',
  'src/platform/surface.cpp',
  'src/render/animation/animation_manager.cpp',
  'src/render/animation/motion_service.cpp',
  'src/render/backend/draw_batches.cpp',
  'src/render/backend/gles_framebuffer.cpp',
  'src/render/backend/gles_picture_reader.cpp',
  'src/render/backend/gles_render_backend.cpp',
  'src/render/backend/gles_texture_manager.cpp',
  'src/render/backend/render_backend.cpp',
  'src/render/core/async_texture_cache.cpp',
  'src/render/core/color.cpp',
  'src/render/core/color_profile.cpp',
  'src/render/core/damage_region.cpp',
  'src/render/core/glass_shape.cpp',
  'src/render/core/heif_library.cpp',
  'src/render/core/raw_preview.cpp',
  'src/render/core/image_decoder.cpp',
  'src/render/core/image_encoder.cpp',
  'src/render/core/icon_color_scheme.cpp',
  'src/render/core/box_blur.cpp',
  'src/render/core/image_file_loader.cpp',
  'src/render/core/image_orientation.cpp',
  'src/render/core/picture_compose.cpp',
  'src/render/core/shader_program.cpp',
  'src/render/core/startup_metrics.cpp',
  'src/render/core/shared_texture_cache.cpp',
  'src/render/core/stb_image_resize_impl.cpp',
  'src/render/core/thumbnail_pipeline.cpp',
  'src/render/core/thumbnail_service.cpp',
  'src/render/gl_shared_context.cpp',
  'src/render/programs/audio_spectrum_program.cpp',
  'src/render/programs/blur_program.cpp',
  'src/render/programs/countdown_ring_program.cpp',
  'src/render/programs/effect_program.cpp',
  'src/render/programs/fancy_audio_visualizer_program.cpp',
  'src/render/programs/fingerprint_program.cpp',
  'src/render/programs/graph_program.cpp',
  'src/render/programs/image_program.cpp',
  'src/render/programs/linear_gradient_program.cpp',
  'src/render/programs/quad_program.cpp',
  'src/render/programs/rect_program.cpp',
  'src/render/programs/screen_corner_program.cpp',
  'src/render/programs/spinner_program.cpp',
  'src/render/programs/texture_shader_program.cpp',
  'src/render/programs/galaxy_program.cpp',
  'src/render/programs/live_scene_program.cpp',
  'src/render/programs/sakura_program.cpp',
  'src/render/programs/turning_galaxy_program.cpp',
  'src/render/galaxy/galaxy_model.cpp',
  'src/render/galaxy/galaxy_view.cpp',
  'src/render/live/live_art.cpp',
  'src/render/live/live_scene.cpp',
  'src/render/live/live_svg.cpp',
  'src/render/live/sakura.cpp',
  'src/render/live/turning_galaxy.cpp',
  'src/render/live/wind.cpp',
  'src/render/programs/shader_scene_program.cpp',
  'src/render/programs/terminal_grid_program.cpp',
  'src/render/programs/wallpaper_mask_program.cpp',
  'src/render/programs/wallpaper_program.cpp',
  'src/render/render_context.cpp',
  'src/render/render_target.cpp',
  'src/render/scene/fancy_audio_visualizer_node.cpp',
  'src/render/scene/graph_node.cpp',
  'src/render/scene/terminal_grid_node.cpp',
  'src/render/scene/terminal_bidi.cpp',
  'src/render/scene/input_area.cpp',
  'src/render/scene/input_dispatcher.cpp',
  'src/render/scene/node.cpp',
  'src/render/scene/accessible.cpp',
  'src/render/scene/cut_content.cpp',
  'src/render/text/cairo_glyph_renderer.cpp',
  'src/render/text/hinted_faces.cpp',
  'src/render/text/text_glyph_atlas.cpp',
  'src/render/text/cairo_text_renderer.cpp',
  'src/render/text/pango_caret.cpp',
  'src/render/text/family_fonts.cpp',
  'src/render/text/font_registry.cpp',
  'src/render/text/terminal_glyph_atlas.cpp',
  'src/render/text/terminal_sprites.cpp',
  'src/render/text/glyph_registry.cpp',
  'src/time/time_format.cpp',
  'src/time/time_locale.cpp',
  'src/ui/app_icon_colorization.cpp',
  'src/ui/app_icon_node.cpp',
  'src/ui/letter_icon.cpp',
  'src/ui/builders.cpp',
  'src/ui/controls/alert.cpp',
  'src/ui/controls/box.cpp',
  'src/ui/controls/button.cpp',
  'src/ui/controls/checkbox.cpp',
  'src/ui/controls/collapsible.cpp',
  'src/ui/controls/color_picker.cpp',
  'src/ui/controls/color_swatch_preview.cpp',
  'src/ui/controls/context_menu.cpp',
  'src/ui/controls/context_menu_popup.cpp',
  'src/ui/controls/control_motion.cpp',
  'src/ui/controls/countdown_ring.cpp',
  'src/ui/controls/drag_source.cpp',
  'src/ui/controls/drop_zone.cpp',
  'src/ui/controls/find_bar.cpp',
  'src/ui/controls/fingerprint.cpp',
  'src/ui/controls/flex.cpp',
  'src/ui/controls/glyph.cpp',
  'src/ui/controls/glyph_picker.cpp',
  'src/ui/controls/graph.cpp',
  'src/ui/controls/grid_tile.cpp',
  'src/ui/controls/grid_view.cpp',
  'src/ui/controls/image.cpp',
  'src/ui/controls/input.cpp',
  'src/ui/text/document.cpp',
  'src/ui/text/document_input.cpp',
  'src/ui/controls/label.cpp',
  'src/ui/controls/list_editor.cpp',
  'src/ui/controls/reorder_controller.cpp',
  'src/ui/controls/reorder_drag.cpp',
  'src/ui/controls/markdown_view.cpp',
  'src/ui/controls/progress_bar.cpp',
  'src/ui/controls/radio_button.cpp',
  'src/ui/controls/range_slider.cpp',
  'src/ui/controls/roving_list_nav.cpp',
  'src/ui/controls/screen_corner.cpp',
  'src/ui/controls/scrollbar.cpp',
  'src/ui/controls/scroll_motion.cpp',
  'src/ui/controls/scroll_view.cpp',
  'src/ui/controls/search_picker.cpp',
  'src/ui/controls/segmented.cpp',
  'src/ui/controls/select.cpp',
  'src/ui/controls/select_dropdown_popup.cpp',
  'src/ui/tooltip/tooltip_manager.cpp',
  'src/ui/controls/selection_list.cpp',
  'src/ui/controls/separator.cpp',
  'src/ui/controls/slider.cpp',
  'src/ui/controls/spacer.cpp',
  'src/ui/controls/spinner.cpp',
  'src/ui/controls/status_row.cpp',
  'protocols/dwindle_tree.cpp',
  'protocols/glass_material.cpp',
  'protocols/glass_role.cpp',
  'protocols/i18n_catalog.cpp',
  'src/ui/controls/stepper.cpp',
  'src/ui/controls/toggle.cpp',
  'src/ui/controls/virtual_grid_view.cpp',
  'src/ui/controls/virtual_list_view.cpp',
  'src/ui/controls/window_buttons.cpp',
  'src/ui/controls/zoom_area.cpp',
  'src/ui/controls/zoom_pan.cpp',
  'src/ui/dialogs/color_picker_dialog.cpp',
  'src/ui/dialogs/color_picker_dialog_popup.cpp',
  'src/ui/dialogs/dialog_popup_host.cpp',
  'src/ui/dialogs/file_dialog.cpp',
  'src/ui/dialogs/file_dialog_popup.cpp',
  'src/ui/dialogs/file_dialog_sheet.cpp',
  'src/ui/files/file_browser.cpp',
  'src/ui/files/file_cells.cpp',
  'src/ui/files/file_format.cpp',
  'src/ui/files/batch_rename.cpp',
  'src/ui/files/file_columns.cpp',
  'src/ui/files/file_gallery.cpp',
  'src/ui/files/photo_edit.cpp',
  'src/ui/files/photo_grid.cpp',
  'src/ui/files/photo_rows.cpp',
  'src/ui/files/photo_dial.cpp',
  'src/ui/files/photo_editor.cpp',
  'src/ui/files/photo_editor_parts.cpp',
  'src/ui/files/photo_editor_remove.cpp',
  'src/ui/files/photo_ink.cpp',
  'src/ui/files/photo_marks.cpp',
  'src/ui/files/photo_fill.cpp',
  'src/ui/files/photo_parts.cpp',
  'src/ui/files/photo_parts_bar.cpp',
  'src/ui/files/photo_shader.cpp',
  'src/ui/files/tab_strip.cpp',
  'src/ui/files/this_pc.cpp',
  'src/ui/files/file_icon.cpp',
  'src/ui/files/type_ahead.cpp',
  'src/ui/files/wallpaper_tile.cpp',
  'src/ui/dialogs/glyph_picker_dialog.cpp',
  'src/ui/dialogs/glyph_picker_dialog_popup.cpp',
  'src/ui/dialogs/layer_popup_host.cpp',
  'src/ui/dialogs/search_picker_popup.cpp',
  'src/ui/drag_drop_controller.cpp',
  'src/ui/contrast.cpp',
  'src/ui/theme_palette.cpp',
  'src/ui/themes/theme_package.cpp',
  'src/ui/themes/theme_store.cpp',
  'src/ui/hover_fade.cpp',
  'src/ui/palette.cpp',
  'src/ui/popup_chrome.cpp',
  'src/ui/popup_return.cpp',
  'src/ui/scroll_into_view.cpp',
  'src/ui/split_layout.cpp',
  'src/ui/split_pane_focus.cpp',
  'src/ui/style.cpp',
  'src/ui/token_slots.cpp',
  'src/ui/surface_shadow.cpp',
  'src/ui/visuals/audio_visualizer.cpp',
  'src/ui/visuals/fancy_audio_visualizer.cpp',
  'src/util/fuzzy_match.cpp',
  'src/util/safe_regex.cpp',
  'src/util/string_utils.cpp',
)

# The OS layer: one implementation per OS behind a shared header.
if host_machine.system() == 'darwin'
  _sys_sources = files('src/core/sys/sys_macos.cpp', 'src/core/files/directory_watcher_macos.cpp',
      'src/core/freedesktop_thumbnails_none.cpp', 'src/a11y/a11y_roots_none.cpp')
elif host_machine.system() == 'linux'
  # The release a crash report names; the packages set ANDROMEDA_VERSION. Only sys_linux.cpp includes it.
  _release = run_command('sh', '-c', 'printf %s "${ANDROMEDA_VERSION:-dev}"', check: true).stdout()
  configure_file(output: 'release_version.h', configuration: {'ANDROMEDA_RELEASE': '"' + _release + '"'})
  _sys_sources = files('src/core/sys/sys_linux.cpp', 'src/core/files/directory_watcher.cpp',
      'src/core/freedesktop_thumbnails.cpp', 'src/a11y/atspi_bridge.cpp', 'src/ui/app_icon.cpp',
      'src/system/icon_resolver.cpp', 'src/system/dconf_read.cpp', 'src/system/icon_theme_poll_source.cpp')
else
  error('no OS layer for ' + host_machine.system())
endif
_sys_sources += files('src/core/sys/sys_posix.cpp', 'protocols/os_posix.cpp')

# The Wayland backend, and code that still calls Linux-only APIs: `just macos-check` builds everything else.
_wayland_sources = files(
  'src/wayland/dsk_surface_client.cpp',
  'src/wayland/hyprland/focus_grab_service.cpp',
  'src/wayland/layer_surface.cpp',
  'src/wayland/output_probe.cpp',
  'src/wayland/popup_surface.cpp',
  'src/wayland/subsurface.cpp',
  'src/wayland/drag_and_drop.cpp',
  'src/wayland/pipe_io.cpp',
  'src/wayland/primary_selection.cpp',
  'src/wayland/drag_icon_surface.cpp',
  'src/wayland/frame_stats.cpp',
  'src/wayland/surface.cpp',
  'src/wayland/text_input_service.cpp',
  'src/wayland/toplevel_surface.cpp',
  'src/wayland/wayland_connection.cpp',
  'src/wayland/wayland_egl_window.cpp',
  'src/wayland/wayland_seat.cpp',
)

_cocoa_sources = files(
  'src/cocoa/cocoa_display.mm',
  'src/cocoa/cocoa_keys.cpp',
  'src/cocoa/cocoa_surface.mm',
)

desk_ui_lib = static_library('desk_ui',
  sources: _desk_ui_sources + _sys_sources + (is_wayland ? _wayland_sources : _cocoa_sources) + _protocol_sources
    + _protocol_headers,
  dependencies: _system_deps,
  include_directories: _desk_ui_inc,
  cpp_args: _warning_args + [
    # paths::assetsRoot() looks for the installed noctalia asset bundle (fonts, translations).
    '-DNOCTALIA_INSTALL_PREFIX="' + get_option('prefix') + '"',
    '-DNOCTALIA_INSTALL_DATADIR="' + get_option('datadir') + '"',
    '-DNOCTALIA_SOURCE_ASSETS_DIR="' + desk_ui_assets_dir + '"',
  ],
  objcpp_args: ['-std=c++23', '-fobjc-arc', '-Wall', '-Wextra', '-Wno-missing-field-initializers', '-Wconversion',
    '-Wshadow'],
)

desk_ui_dep = declare_dependency(
  link_with: desk_ui_lib,
  dependencies: _system_deps,
  include_directories: _desk_ui_inc,
  sources: _protocol_headers,
  compile_args: _tokens_runtime,
)

# Many unit tests in one program, for every project with this subproject: a test file includes tests/test_main.h, and
# the program is built from the template with the names of its tests. The first argument picks the test.
desk_test_main = files('tests/test_main.cpp.in')
desk_test_symbol_clashes = files('tests/test_symbol_clashes.py')
# Native objects and source locations let the symbol check see definitions before linking.
desk_group_test_options = ['b_ndebug=false', 'b_lto=false']
desk_group_test_args = ['-Werror=return-type'] + (get_option('debug') ? [] : ['-g1'])

if not meson.is_subproject()
  test('document_open', executable('document_open_test', 'tests/document_open_test.cpp', dependencies: desk_ui_dep))
endif

if is_wayland and not meson.is_subproject()
  # Windows builds these two alone.
  test('poll_schedule', executable('poll_schedule_test', 'tests/poll_schedule_test.cpp', dependencies: desk_ui_dep))
  test('poll_loop', executable('poll_loop_test', 'tests/poll_loop_test.cpp', dependencies: desk_ui_dep))
  _dbus_run_session = find_program('dbus-run-session', required: false)
  if _dbus_run_session.found()
    test('thumbnailer_deadline', _dbus_run_session, args: ['--',
      executable('thumbnailer_deadline_test', 'tests/thumbnailer_deadline_test.cpp', dependencies: desk_ui_dep)])
  endif

  _test_groups = {
    'test-photos': ['photo_edit', 'photo_fill', 'photo_marks', 'photo_parts', 'photo_rows', 'raw_preview'],
    'test-ui': ['draw_batches', 'file_name_wrap', 'freedesktop_thumbnails', 'hinted_faces', 'letter_icon', 'media_info',
      'menu_aim', 'path_fold', 'popup_place', 'slider_segmented', 'text_document', 'tooltip_rebuild', 'virtual_grid_reflow'],
  }
  _group_test_exes = []
  foreach _program, _names : _test_groups
    _sources = []
    foreach _name : _names
      _sources += files('tests' / (_name + '_test.cpp'))
    endforeach
    _exe = executable(_program, _sources,
      configure_file(input: desk_test_main, output: _program + '.cpp',
        configuration: {'TEST_NAMES': '"' + '", "'.join(_names) + '"'}),
      dependencies: desk_ui_dep, override_options: desk_group_test_options, cpp_args: desk_group_test_args)
    _group_test_exes += _exe
    foreach _name : _names
      test(_name, _exe, args: [_name])
    endforeach
  endforeach
  test('test_symbol_clashes', find_program('python3'),
    args: [desk_test_symbol_clashes, find_program('nm').full_path()] + _group_test_exes, timeout: 120)
endif

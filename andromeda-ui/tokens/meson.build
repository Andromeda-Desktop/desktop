# One header per [component.*] table of protocol/design-tokens.toml, so a changed token compiles only the files that use
# its component. The generator stops when this list and the tables differ.
_token_components = [
  'agent', 'agents', 'badge', 'bar', 'bar_scrim', 'button', 'calendar', 'captions', 'capture',
  'check', 'command_palette', 'desktop_clock', 'desktop_edit', 'dialog', 'dock', 'edit', 'editor', 'empty', 'field', 'files',
  'grid', 'hover_panel', 'hover_ring', 'island', 'island_center', 'large_text', 'launcher', 'launcher_start',
  'link', 'list', 'lock', 'markup', 'media', 'menu', 'mixer', 'note', 'notification', 'now', 'osk', 'page',
  'page_dots', 'person', 'phone', 'player', 'popover', 'prefs', 'quick_capture', 'range', 'recording',
  'round_icon', 'scan', 'screen_flash', 'scrollbar', 'search_highlight', 'segmented', 'settings', 'share_qr',
  'sheet', 'shelf', 'sidebar', 'slider', 'snap_assist', 'snap_flyout', 'split', 'stepper', 'switcher', 'tabs',
  'taskbar', 'terminal', 'tile', 'toast', 'toggle', 'tooltip', 'tray', 'viewer', 'window', 'window_buttons',
  'zoom',
]

_token_component_headers = []
foreach _c : _token_components
  _token_component_headers += _c + '.h'
endforeach

_protocol_headers += custom_target('design-token-components',
  input: _tokens_input,
  output: _token_component_headers,
  command: [find_program('python3'), '@INPUT0@', '@INPUT1@', '@INPUT2@', '--split', '@OUTPUT@'],
)

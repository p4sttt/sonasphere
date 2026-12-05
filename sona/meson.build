sona_inc = include_directories('include')
library_install_dir = get_option('datadir') / 'sonasphere' / 'stdlib'
installed_library = get_option('prefix') / library_install_dir
paths = configuration_data()
fs = import('fs')
library_from_bin = fs.is_absolute(library_install_dir) ? library_install_dir : fs.relative_to(
  installed_library, get_option('prefix') / get_option('bindir'),
)
paths.set_quoted('SONA_DATA_LIBRARY', library_from_bin)
paths.set_quoted('SONA_BUILD_LIBRARY', meson.project_source_root() / 'stdlib')
paths.set_quoted('SONA_INSTALLED_LIBRARY', installed_library)
paths.set_quoted('SONA_BUILD_RENDERER', renderer.full_path())
paths.set_quoted('SONA_BUILD_BIN', meson.current_build_dir())
configure_file(output: 'sona_paths.hpp', configuration: paths)
install_data('../stdlib/prelude.sona', '../stdlib/drums.sona', '../stdlib/fx.sona', '../stdlib/synth.sona', install_dir: library_install_dir)

install_subdir('../stdlib/hits', install_dir: library_install_dir)
install_data('../LICENSE', install_dir: get_option('datadir') / 'licenses' / meson.project_name())

sona_lib = static_library(
  'sona',
  'src/calendar.cpp',
  'src/parser.cpp',
  'src/live.cpp',
  'src/midi_clock.cpp',
  'src/files.cpp',
  'src/render.cpp',
  'src/evaluate.cpp',
  'src/check.cpp',
  'src/arrangement.cpp',
  'src/sound_graph.cpp',
  'src/client.cpp',
  'src/graph.cpp',
  'src/lower.cpp',
  'src/session.cpp',
  include_directories: sona_inc,
  dependencies: bitvm_proto_dep,
)
sona_dep = declare_dependency(
  include_directories: sona_inc,
  link_with: sona_lib,
  dependencies: bitvm_proto_dep,
)

midi_source = 'src/midi_unavailable.cpp'
midi_deps = []
if host_machine.system() == 'darwin'
  midi_dep = dependency('appleframeworks', modules: ['CoreMIDI', 'CoreFoundation'], required: get_option('midi'))
  if midi_dep.found()
    midi_source = 'src/midi_coremidi.cpp'
    midi_deps += midi_dep
  endif
elif host_machine.system() == 'linux'
  midi_dep = dependency('alsa', required: get_option('midi'))
  if midi_dep.found()
    midi_source = 'src/midi_alsa.cpp'
    midi_deps += midi_dep
  endif
elif get_option('midi').enabled()
  error('MIDI output requires CoreMIDI on macOS or ALSA Sequencer on Linux')
endif

sona_cli = executable(
  'sona', 'app/main.cpp', 'app/input.cpp', midi_source,
  dependencies: [sona_dep, dependency('libedit')] + midi_deps,
  install: true,
)

sona_lsp = executable(
  'sona-lsp', 'lsp/main.cpp', 'lsp/coordinates.cpp', 'lsp/symbols.cpp',
  dependencies: [sona_dep, dependency('json-c', version: '>=0.15', include_type: 'system')],
  install: true,
)

if gtest_dep.found()
  subdir('tests')
endif

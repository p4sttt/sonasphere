sona_inc = include_directories('include')
library_install_dir = get_option('datadir') / 'sonasphere' / 'stdlib'
paths = configuration_data()
paths.set_quoted('SONA_DATA_LIBRARY', library_install_dir)
paths.set_quoted('SONA_BUILD_LIBRARY', meson.project_source_root() / 'stdlib')
paths.set_quoted('SONA_INSTALLED_LIBRARY', get_option('prefix') / library_install_dir)
paths.set_quoted('SONA_BUILD_RENDERER', renderer.full_path())
paths.set_quoted('SONA_BUILD_BIN', meson.current_build_dir())
configure_file(output: 'sona_paths.hpp', configuration: paths)
install_data('../stdlib/prelude.sona', '../stdlib/drums.sona', install_dir: library_install_dir)

sona_lib = static_library(
  'sona',
  'src/calendar.cpp',
  'src/parser.cpp',
  'src/live.cpp',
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

sona_cli = executable('sona', 'app/main.cpp', dependencies: sona_dep, install: true)

if gtest_dep.found()
  subdir('tests')
endif

sona_inc = include_directories('include')
sona_lib = static_library(
  'sona',
  'src/calendar.cpp',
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

executable('sona', 'app/main.cpp', dependencies: sona_dep, install: true)

if gtest_dep.found()
  subdir('tests')
endif

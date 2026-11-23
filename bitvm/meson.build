# Audio engine and the bitvmd daemon. Knows nothing about sona:
# its only input is the protocol from shared/.
alsa = get_option('alsa').require(
  host_machine.system() == 'linux', error_message: 'ALSA requires Linux',
)
coreaudio = get_option('coreaudio').require(
  host_machine.system() == 'darwin', error_message: 'Core Audio requires macOS',
)
alsa_dep = dependency('alsa', required: alsa)
coreaudio_dep = dependency('appleframeworks', modules: ['AudioToolbox'], required: coreaudio)
device_deps = []
device_source = 'src/device_unavailable.cpp'
if coreaudio_dep.found()
  device_source = 'src/device_coreaudio.cpp'
  device_deps += coreaudio_dep
elif alsa_dep.found()
  device_source = 'src/device_alsa.cpp'
  device_deps += alsa_dep
endif
sndfile_dep = dependency('sndfile', required: get_option('sndfile'))

bitvm_inc = include_directories('include')

bitvm_lib = static_library(
  'bitvm',
  'src/backend.cpp',
  device_source,
  'src/buses.cpp',
  'src/engine.cpp',
  'src/effects.cpp',
  'src/graph.cpp',
  'src/node_tree.cpp',
  'src/score.cpp',
  'src/sample.cpp',
  'src/time_map.cpp',
  include_directories: bitvm_inc,
  dependencies: [bitvm_proto_dep, threads_dep, sndfile_dep] + device_deps,
  cpp_args: sndfile_dep.found() ? ['-DBITVM_HAVE_SNDFILE=1'] : [],
)

bitvm_dep = declare_dependency(
  include_directories: bitvm_inc,
  link_with: bitvm_lib,
  dependencies: [bitvm_proto_dep, threads_dep, sndfile_dep] + device_deps,
)

live_sources = files('bitvmd/server.cpp', 'bitvmd/playback.cpp', 'bitvmd/read_poller.cpp')
jack_dep = dependency('jack', required: get_option('jack'))
daemon = executable(
  'bitvmd', 'bitvmd/main.cpp', live_sources,
  jack_dep.found() ? files('bitvmd/jack_playback.cpp') : [],
  dependencies: [bitvm_dep, jack_dep],
  cpp_args: jack_dep.found() ? ['-DBITVM_HAVE_JACK'] : [],
  install: true,
)

ctl = executable('bitvmctl', 'tools/ctl.cpp', 'tools/monitor.cpp', dependencies: [bitvm_proto_dep, threads_dep], install: true)

renderer = executable('bitvm-render', 'tools/render.cpp', dependencies: bitvm_dep, install: true)

if gtest_dep.found()
  subdir('tests')
endif

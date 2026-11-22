# Each entry is a gtest file <name>.cpp in this directory.
bitvm_tests = [
  'core',
  'dsp',
  'device',
  'live_control',
  'offline',
  'playback',
  'rt',
]

wrap_malloc = host_machine.system() == 'linux'
device_test_env = environment()
if alsa_dep.found()
  bitvm_tests += ['alsa_drain']
  device_test_env.set('ALSA_CONFIG_PATH', meson.current_source_dir() / 'alsa_null.conf')
  device_test_env.set('BITVM_TEST_AUDIO_DEVICE', '1')
endif

foreach name : bitvm_tests
  test(
    name,
    executable(
      name,
      [name + '.cpp'] + (name == 'playback' ? live_sources : []),
      dependencies: [bitvm_dep, gtest_dep],
      cpp_args: name == 'rt' and wrap_malloc ? ['-DBITVM_WRAP_MALLOC'] : [],
      link_args: name == 'rt' and wrap_malloc ? [
        '-Wl,--wrap=malloc', '-Wl,--wrap=calloc', '-Wl,--wrap=realloc', '-Wl,--wrap=free',
      ] : [],
    ),
    suite: 'bitvm',
    env: name == 'device' ? device_test_env : environment(),
  )
endforeach

test(
  'server',
  executable(
    'server', 'server.cpp',
    dependencies: [bitvm_proto_dep, threads_dep, gtest_dep],
    cpp_args: [
      '-DTEST_SAMPLE_LOADING=' + (sndfile_dep.found() ? '1' : '0'),
      '-DDAEMON_PATH="' + daemon.full_path() + '"',
      '-DRENDER_PATH="' + renderer.full_path() + '"',
      '-DCTL_PATH="' + ctl.full_path() + '"',
      '-DGRAPH_PATH="' + meson.project_source_root() / 'examples/offline/ping.bvg' + '"',
    ],
  ),
  depends: [daemon, ctl, renderer],
  suite: 'bitvm',
  env: device_test_env,
  timeout: 90,
)

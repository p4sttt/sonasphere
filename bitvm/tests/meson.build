# Each entry is a gtest file <name>.cpp in this directory.
bitvm_tests = [
  'core',
  'dsp',
  'device',
  'live_control',
  'offline',
  'rt',
]

wrap_malloc = host_machine.system() == 'linux'
device_test_env = environment()
if alsa_dep.found()
  device_test_env.set('ALSA_CONFIG_PATH', meson.current_source_dir() / 'alsa_null.conf')
  device_test_env.set('BITVM_TEST_AUDIO_DEVICE', '1')
endif

foreach name : bitvm_tests
  test(
    name,
    executable(
      name,
      name + '.cpp',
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

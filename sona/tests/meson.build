foreach name : ['client_wire', 'musical_clock', 'live_session']
  test(
    name,
    executable(name, name + '.cpp', dependencies: [sona_dep, gtest_dep]),
    suite: 'sona',
    env: [
      'SONA_TEST_DAEMON=' + daemon.full_path(),
      'SONA_TEST_SAMPLE=' + (sndfile_dep.found() ? meson.project_source_root() / 'examples/offline/pluck.wav' : ''),
    ],
    depends: daemon,
  )
endforeach

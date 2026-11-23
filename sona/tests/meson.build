foreach name : ['client_wire', 'musical_clock', 'language', 'live_session', 'live_language', 'file_modes', 'repl_input']
  test(
    name,
    executable(name, name + '.cpp', dependencies: [sona_dep, gtest_dep]),
    suite: 'sona',
    env: [
      'SONA_STDLIB=' + meson.project_source_root() / 'stdlib',
      'SONA_FIRST_EXAMPLE=' + meson.project_source_root() / 'examples/first.sona',
      'SONA_TEST_CLI=' + sona_cli.full_path(),
      'SONA_TEST_DAEMON=' + daemon.full_path(),
      'SONA_TEST_SAMPLE=' + (sndfile_dep.found() ? meson.project_source_root() / 'examples/offline/pluck.wav' : ''),
    ],
    depends: [daemon, sona_cli, renderer],
  )
endforeach

test(
  'lsp', find_program('python3'), args: [files('lsp.py'), sona_lsp],
  suite: 'sona',
)

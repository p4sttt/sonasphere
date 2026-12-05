foreach name : ['client_wire', 'musical_clock', 'midi_clock', 'language', 'live_session', 'live_language', 'file_modes', 'repl_input']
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

if midi_deps.length() > 0
  midi_receiver = executable('midi_receiver', 'midi_receiver.cpp', dependencies: midi_deps)
  test(
    'midi_output', find_program('python3'),
    args: [files('midi_output.py'), sona_cli, daemon, midi_receiver],
    suite: 'sona', is_parallel: false,
  )
endif

if sndfile_dep.found()
  test(
    'synth', find_program('python3'),
    args: [files('synth.py'), sona_cli, files('../../docs/language.md'), daemon],
    suite: 'sona', depends: renderer,
  )
endif

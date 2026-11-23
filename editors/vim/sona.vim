packadd lsp

augroup sona_filetype
  autocmd!
  autocmd BufRead,BufNewFile *.sona setfiletype sona
augroup END

call LspAddServer([#{
      \ name: 'sona',
      \ filetype: ['sona'],
      \ path: exepath('sona-lsp'),
      \ omnicompl: v:true,
      \ args: []
      \ }])

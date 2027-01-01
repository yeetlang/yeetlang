" ftplugin/yeet.vim
" Buffer-local settings for Yeet source files

if exists("b:did_ftplugin")
  finish
endif
let b:did_ftplugin = 1

" Indentation — 4 spaces, no tabs
setlocal expandtab
setlocal tabstop=4
setlocal shiftwidth=4
setlocal softtabstop=4

" Don't wrap long lines by default (message sends can get wide)
setlocal nowrap

" Comment string for gcc / commentary.vim
setlocal commentstring=//\ %s

" Folding on block comments
setlocal foldmethod=syntax

" Match brackets and braces for % navigation
setlocal matchpairs+=<:>

" Errors and warnings from `yeet check --json` (autoload/yeet.vim): on save, and on
" :YeetCheck, into the location list and the sign column.
command! -buffer YeetCheck call yeet#check(0)
augroup yeet_check_buffer
  autocmd! * <buffer>
  autocmd BufWritePost <buffer> if get(g:, 'yeet_check_on_save', 1) | call yeet#check(0) | endif
  autocmd CursorMoved  <buffer> call yeet#echo_cursor()
  autocmd BufWipeout   <buffer> call yeet#forget(str2nr(expand('<abuf>')))
augroup END

" Undo the ftplugin settings when switching away from this buffer
let b:undo_ftplugin = "setl et< ts< sw< sts< wrap< cms< fdm< mps<"
      \ . " | silent! delcommand -buffer YeetCheck | execute 'autocmd! yeet_check_buffer * <buffer>'"

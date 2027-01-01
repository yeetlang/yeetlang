" autoload/yeet.vim
" Errors and warnings from `yeet check --json`, in the location list and the sign column.
" Vim 8.1+ (job_start) and Neovim (jobstart) run the check in the background; any other
" Vim runs it in the foreground. The ftplugin calls yeet#check() on save and on :YeetCheck.
"
" Settings (set them in your vimrc / init.vim):
"   g:yeet_path            the yeet CLI: a binary, the folder it is in, or a name on $PATH
"                          (default "yeet"; not on $PATH -> ~/.config/yeet/sdk/bin/yeet)
"   g:yeet_check_on_save   1 (default): check each .yeet file when it is written
"   g:yeet_open_loclist    1: open the location list when there are errors (default 0)
"   g:yeet_echo_diagnostic 1 (default): show the diagnostic of the cursor's line below

let s:jobs = {}          " bufnr -> job of the check running for it
let s:diags = {}         " bufnr -> {line: [diagnostic, ...]} for this buffer's own file
let s:echoed = 0

function! yeet#bin() abort
  let l:raw = expand(get(g:, 'yeet_path', 'yeet'))
  if isdirectory(l:raw)
    return l:raw . '/yeet'
  endif
  if l:raw =~# '/'
    return l:raw
  endif
  if executable(l:raw)
    return l:raw
  endif
  let l:sdk = expand('~/.config/yeet/sdk/bin/') . l:raw
  return executable(l:sdk) ? l:sdk : l:raw
endfunction

function! s:define_signs() abort
  if exists('s:signs_defined') || !exists('*sign_define')
    return
  endif
  call sign_define('YeetError',   {'text': '✖', 'texthl': 'ErrorMsg'})
  call sign_define('YeetWarning', {'text': '⚠', 'texthl': 'WarningMsg'})
  let s:signs_defined = 1
endfunction

" Check the file of buffer `bufnr` (the current one when 0).
function! yeet#check(bufnr) abort
  let l:buf = a:bufnr ? a:bufnr : bufnr('%')
  let l:file = fnamemodify(bufname(l:buf), ':p')
  if l:file ==# '' || fnamemodify(l:file, ':e') !=# 'yeet' || !filereadable(l:file)
    return
  endif
  let l:bin = yeet#bin()
  if !executable(l:bin)
    echohl WarningMsg | echom 'Yeet: the yeet CLI was not found (set g:yeet_path)' | echohl None
    return
  endif
  call s:stop(l:buf)
  let l:cmd = [l:bin, 'check', '--json', l:file]
  let l:cwd = fnamemodify(l:file, ':h')
  if has('nvim')
    let l:out = []
    let s:jobs[l:buf] = jobstart(l:cmd, {
          \ 'cwd': l:cwd, 'stdout_buffered': 1,
          \ 'on_stdout': {j, data, e -> extend(l:out, data)},
          \ 'on_exit': {j, code, e -> s:done(l:buf, l:file, join(l:out, "\n"))}})
  elseif exists('*job_start') && v:version >= 801
    " close_cb, not exit_cb: it runs after the last of the output has been read.
    let l:out = []
    let s:jobs[l:buf] = job_start(l:cmd, {
          \ 'cwd': l:cwd, 'in_io': 'null', 'err_io': 'null',
          \ 'out_cb': {ch, msg -> add(l:out, msg)},
          \ 'close_cb': {ch -> s:done(l:buf, l:file, join(l:out, "\n"))}})
  else
    let l:here = getcwd()
    execute 'lcd ' . fnameescape(l:cwd)
    let l:raw = system(join(map(copy(l:cmd), 'shellescape(v:val)')) . ' 2>/dev/null')
    execute 'lcd ' . fnameescape(l:here)
    call s:done(l:buf, l:file, l:raw)
  endif
endfunction

function! s:stop(buf) abort
  if !has_key(s:jobs, a:buf)
    return
  endif
  let l:job = remove(s:jobs, a:buf)
  if has('nvim')
    silent! call jobstop(l:job)
  elseif exists('*job_stop')
    silent! call job_stop(l:job)
  endif
endfunction

function! s:done(buf, file, raw) abort
  silent! call remove(s:jobs, a:buf)
  if !bufexists(a:buf)
    return
  endif
  try
    let l:data = json_decode(a:raw)
  catch
    let l:data = {}
  endtry
  if type(l:data) != type({}) || !has_key(l:data, 'errors')
    echohl WarningMsg | echom 'Yeet: `yeet check --json` gave no result' | echohl None
    return
  endif
  call s:apply(a:buf, a:file, l:data)
endfunction

function! s:apply(buf, file, data) abort
  let l:items = []
  let l:mine = {}
  let l:here = resolve(a:file)
  for [l:sev, l:type] in [['errors', 'E'], ['warnings', 'W'], ['notes', 'I']]
    for l:d in get(a:data, l:sev, [])
      let l:text = get(l:d, 'message', '')
      if get(l:d, 'hint', '') !=# ''
        let l:text .= '  → ' . l:d.hint
      endif
      let l:f = get(l:d, 'file', '') ==# '' ? a:file : l:d.file
      let l:item = {'filename': l:f, 'lnum': get(l:d, 'line', 1), 'col': get(l:d, 'col', 1),
            \ 'type': l:type, 'text': l:text}
      call add(l:items, l:item)
      if resolve(l:f) ==# l:here && l:type !=# 'I'
        let l:mine[l:item.lnum] = add(get(l:mine, l:item.lnum, []), l:item)
      endif
    endfor
  endfor
  let s:diags[a:buf] = l:mine
  " The location list of every window that shows the buffer.
  for l:win in win_findbuf(a:buf)
    call setloclist(l:win, [], 'r', {'title': 'yeet check', 'items': l:items})
  endfor
  call s:place_signs(a:buf, l:mine)
  let l:ne = len(get(a:data, 'errors', []))
  let l:nw = len(get(a:data, 'warnings', []))
  if l:ne || l:nw
    let l:msg = 'Yeet: ' . l:ne . ' error' . (l:ne == 1 ? '' : 's') . ', ' . l:nw . ' warning' . (l:nw == 1 ? '' : 's')
    if l:ne && get(a:data.errors[0], 'file', '') !=# '' && resolve(a:data.errors[0].file) !=# l:here
      let l:msg .= ' (first in ' . fnamemodify(a:data.errors[0].file, ':t') . ':' . a:data.errors[0].line . ')'
    endif
    execute (l:ne ? 'echohl ErrorMsg' : 'echohl WarningMsg')
    echo l:msg . '  — :lopen to list'
    echohl None
    if l:ne && get(g:, 'yeet_open_loclist', 0) && bufnr('%') == a:buf
      lwindow
    endif
  else
    echo 'Yeet: OK'
  endif
endfunction

function! s:place_signs(buf, mine) abort
  if !exists('*sign_place')
    return
  endif
  call s:define_signs()
  call sign_unplace('yeet', {'buffer': a:buf})
  for [l:lnum, l:list] in items(a:mine)
    let l:name = len(filter(copy(l:list), 'v:val.type ==# "E"')) ? 'YeetError' : 'YeetWarning'
    call sign_place(0, 'yeet', l:name, a:buf, {'lnum': str2nr(l:lnum)})
  endfor
endfunction

" The diagnostics found for buffer `buf` on line `lnum` (for tests and the echo).
function! yeet#diagnostics(buf, lnum) abort
  return get(get(s:diags, a:buf, {}), a:lnum, [])
endfunction

" Show the first diagnostic of the cursor's line below; clear what this echoed before.
function! yeet#echo_cursor() abort
  if !get(g:, 'yeet_echo_diagnostic', 1)
    return
  endif
  let l:list = yeet#diagnostics(bufnr('%'), line('.'))
  if empty(l:list)
    if s:echoed
      echo ''
      let s:echoed = 0
    endif
    return
  endif
  let l:d = l:list[0]
  let l:text = (l:d.type ==# 'E' ? '✖ ' : '⚠ ') . l:d.text
  execute (l:d.type ==# 'E' ? 'echohl ErrorMsg' : 'echohl WarningMsg')
  echo strpart(l:text, 0, &columns - 12)
  echohl None
  let s:echoed = 1
endfunction

" Forget a buffer's results (its signs go with it).
function! yeet#forget(buf) abort
  call s:stop(a:buf)
  silent! call remove(s:diags, a:buf)
endfunction

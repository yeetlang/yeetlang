" indent/yeet.vim
" Indentation rules for Yeet source files

if exists("b:did_indent")
  finish
endif
let b:did_indent = 1

setlocal indentexpr=YeetIndent()
setlocal indentkeys=0{,0},0],!^F,o,O,e

function! YeetIndent()
  let lnum = prevnonblank(v:lnum - 1)
  if lnum == 0
    return 0
  endif

  let prevline = getline(lnum)
  let ind = indent(lnum)

  " Increase indent after opening brace or bracket
  if prevline =~ '[{\[]\s*$'
    let ind += &shiftwidth
  endif

  " Decrease indent for closing brace or bracket
  let thisline = getline(v:lnum)
  if thisline =~ '^\s*[}\]]'
    let ind -= &shiftwidth
  endif

  return ind
endfunction

let b:undo_indent = "setl indentexpr< indentkeys<"

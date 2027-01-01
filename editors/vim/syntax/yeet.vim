" Vim syntax file
" Language:     Yeet
" Maintainer:   yeet-vim package
" Version:      0.100.4
" Description:  Syntax highlighting for the Yeet programming language

if exists("b:current_syntax")
  finish
endif

" ── Comments ──────────────────────────────────────────────────────────────

syn keyword yeetTodo contained TODO FIXME NOTE HACK XXX
syn region  yeetComment start="//" end="$"   contains=yeetTodo keepend
syn region  yeetComment start="/\*" end="\*/" contains=yeetTodo,yeetComment fold

" ── Strings ───────────────────────────────────────────────────────────────

syn match   yeetEscape    contained /\\["\\/bfnrt]/
syn match   yeetEscape    contained /\\u[0-9A-Fa-f]\{4}/
syn match   yeetBadEscape contained /\\./
syn match   yeetPlaceholder contained /%\{1,2}/
syn region  yeetString start=/"/ end=/"/ skip=/\\"/ contains=yeetEscape,yeetBadEscape,yeetPlaceholder keepend

" ── Numbers ───────────────────────────────────────────────────────────────

syn match   yeetFloat   /\<\d\+\.\d\+\>/
syn match   yeetInteger /\<\d\+\>/

" ── Constants ─────────────────────────────────────────────────────────────

syn keyword yeetBoolean true false
syn keyword yeetNull    null

" ── Storage modifiers ─────────────────────────────────────────────────────

syn keyword yeetStorageClass const readonly private protected computed

" ── Ownership annotation blocks: weak { } / strong { } ───────────────────

syn keyword yeetOwnership weak strong

" ── Type declarations ─────────────────────────────────────────────────────

syn keyword yeetStructure class protocol enum extend

" ── Import ─────────────────────────────────────────────────────────────────
" `import Yeet.Graphics.UI: Window, Button as B;` — dotted namespace, then names
" `import Alice.Strings: String+Truncation;` — a category of extensions on String
" (`include` left the language in imports v0.14: files join a namespace by folder)

syn keyword yeetImport import

" ── Control flow ──────────────────────────────────────────────────────────

syn keyword yeetConditional  if else match guard
syn keyword yeetException    try catch finally throw
syn keyword yeetRepeat       repeat until break continue
syn keyword yeetLabel        as max exhausted

" ── Operators and misc keywords ───────────────────────────────────────────

syn keyword yeetOperator and or
syn keyword yeetReturn   return

" ── self / super ──────────────────────────────────────────────────────────

syn keyword yeetSelf  self
syn keyword yeetSuper super

" ── Built-in core types ───────────────────────────────────────────────────
" Always available without an import: the prelude, the 30 names Yeet.Core exports.

syn keyword yeetBuiltinType
      \ Int Float String Bool Array Map
      \ Set Entry Bytes Math Console ConsoleStream
      \ ConsoleInputStream Stream MutableString StringBuilder Match MatchResult
      \ Payload TypeRef Equatable YTObject Exception FileNotFoundException
      \ FilesystemException GuardException HandleClosedException IndexOutOfBoundsException NullReferenceException ParseException

" ── Stdlib types (imported modules) ──────────────────────────────────────
" Grouped by module for readability; all map to the same highlight group.

" IO
syn keyword yeetStdlibType File OS Path Args

" Stream
syn keyword yeetStdlibType FileStream BufferStream NullStream

" Data
syn keyword yeetStdlibType DataTree JSON XML

" Time / Crypto
syn keyword yeetStdlibType Date Duration
syn keyword yeetStdlibType Hash Base64

" Network / Socket
syn keyword yeetStdlibType HTTP HTTPResponse StreamHandler NetworkException
syn keyword yeetStdlibType Socket

" Concurrency
syn keyword yeetStdlibType Thread
syn keyword yeetStdlibType ControlBus PacketHandler
syn keyword yeetStdlibType BackgroundTimer TimerHandler

" Database
syn keyword yeetStdlibType DB DBRow
syn keyword yeetStdlibType MySQLDB MySQLRow

" UI — window / chrome
syn keyword yeetStdlibType Window MenuBar StatusBar

" UI — widgets
syn keyword yeetStdlibType Label Button TextInput Checkbox Toggle Slider
syn keyword yeetStdlibType Dropdown SelectList NumberInput Image

" UI — containers
syn keyword yeetStdlibType VerticalList HorizontalList Splitter ScrollView
syn keyword yeetStdlibType TabView ZStack

" UI — base / theme
syn keyword yeetStdlibType UIElement UIControl UIContainerBase
syn keyword yeetStdlibType ThemeRegistry ComponentStyle

" ── Collection / traversal messages ───────────────────────────────────────
" Common enough to get their own highlight group.

syn keyword yeetTraversal
      \ forEach map filter find any all sortedBy reduce
      \ do with
      \ append appendAll remove removeAll includes
      \ first last keys values entries count
" `contains` is a :syn-keyword argument name, so it can't be listed above.
syn match yeetTraversal "\<contains\>"

" ── Method prefix  - / + ──────────────────────────────────────────────────

syn match   yeetMethodPrefix /^\s*[-+]\s*\ze(/
syn match   yeetMethodPrefix /^\s*[-+]\s*\ze[a-zA-Z_]/

" ── Return type annotation  (Type) or (Type?) ────────────────────────────

syn match   yeetReturnType /([A-Z][A-Za-z0-9_?]*)/

" ── Closure element binding  @(Type)name ─────────────────────────────────

syn match   yeetClosureAt /@/ nextgroup=yeetClosureType skipwhite
syn match   yeetClosureType /([A-Z][A-Za-z0-9_?]*)/ contained nextgroup=yeetClosureParam skipwhite
syn match   yeetClosureParam /[a-z_][A-Za-z0-9_]*/ contained

" ── Capture list  with:<var, var> ─────────────────────────────────────────

syn match   yeetCaptureOpen /\(with:\)\@<=</ nextgroup=yeetCaptureBody
syn region  yeetCaptureBody start=/\(with:\)\@<=</ end=/>/ contains=yeetCaptureVar,yeetCaptureSep keepend
syn match   yeetCaptureVar  /[a-z_][A-Za-z0-9_]*/ contained
syn match   yeetCaptureSep  /,/ contained

" ── Message send brackets  [ ... ] ───────────────────────────────────────

syn match   yeetBracket /[\[\]]/

" Class-name receiver: first word after `[` that starts with a capital.
syn match   yeetMsgReceiver /\[\s*\zs[A-Z][A-Za-z0-9_]*/

" Keyword selectors: word immediately followed by `:` (not `::`)
syn match   yeetSelector /\<[a-z_][A-Za-z0-9_]*:/

" ── Protocol conformance list  <Protocol, Protocol> ───────────────────────

syn match   yeetProtocolConformance /<[A-Z][A-Za-z0-9_, ]*>/ contains=yeetProtocolName
syn match   yeetProtocolName /[A-Z][A-Za-z0-9_]*/ contained

" ── Nullable / null-safety operators ──────────────────────────────────────

syn match   yeetNullable /\([A-Z][A-Za-z0-9_]*\)\@<=?/
syn match   yeetNullCoal /??\@!/
syn match   yeetNullProp /?\./
syn match   yeetNullCoal /?? /me=e-1

" ── Arrow operator (match arms) ───────────────────────────────────────────

syn match   yeetArrow /->/

" ── Wildcard ──────────────────────────────────────────────────────────────

syn match   yeetWildcard /\<_\>/

" ── User-defined type names (PascalCase, not already matched) ─────────────

syn match   yeetTypeName /\<[A-Z][A-Za-z0-9_]*\>/

" ─────────────────────────────────────────────────────────────────────────
" Highlight links
" ─────────────────────────────────────────────────────────────────────────

" Highlight the dotted path after `import` (e.g. Yeet.Foundation.OS, Alice.Charts).
" Defined after the type-name rules so it wins on the path's capitalised segments.
syn match   yeetImportPath /\(import\s\+\)\@<=[A-Za-z_][A-Za-z0-9_.]*/
" The `+` of an extensions entry (`String+`, `String+Truncation`) on an import line.
syn match   yeetImportExt /\(^\s*import\>.*\<[A-Z][A-Za-z0-9_]*\)\@<=+/
" The `+` of a category name in an `extend` header (`extend String+Truncation`).
syn match   yeetImportExt /\(^\s*extend\>\s\+[A-Z][A-Za-z0-9_]*\)\@<=+/

hi def link yeetComment        Comment
hi def link yeetTodo           Todo

hi def link yeetString         String
hi def link yeetEscape         SpecialChar
hi def link yeetBadEscape      Error
hi def link yeetPlaceholder    Special

hi def link yeetFloat          Float
hi def link yeetInteger        Number

hi def link yeetBoolean        Boolean
hi def link yeetNull           Constant

hi def link yeetStorageClass   StorageClass
hi def link yeetOwnership      StorageClass
hi def link yeetStructure      Structure

hi def link yeetImport         Include
hi def link yeetImportPath     String
hi def link yeetImportExt      Operator

hi def link yeetConditional    Conditional
hi def link yeetException      Exception
hi def link yeetRepeat         Repeat
hi def link yeetLabel          Label
hi def link yeetOperator       Operator
hi def link yeetReturn         Statement

hi def link yeetSelf           Special
hi def link yeetSuper          Special

hi def link yeetBuiltinType    Type
hi def link yeetStdlibType     Type
hi def link yeetTypeName       Type

hi def link yeetTraversal      Function

hi def link yeetMethodPrefix   Define
hi def link yeetReturnType     Type

hi def link yeetClosureAt      Operator
hi def link yeetClosureType    Type
hi def link yeetClosureParam   Identifier

hi def link yeetCaptureOpen    Delimiter
hi def link yeetCaptureBody    Normal
hi def link yeetCaptureVar     Identifier
hi def link yeetCaptureSep     Delimiter

hi def link yeetBracket        Delimiter
hi def link yeetMsgReceiver    Type
hi def link yeetSelector       Function

hi def link yeetProtocolConformance  Normal
hi def link yeetProtocolName         Type

hi def link yeetNullable       Operator
hi def link yeetNullCoal       Operator
hi def link yeetNullProp       Operator
hi def link yeetArrow          Operator
hi def link yeetWildcard       Special

let b:current_syntax = "yeet"

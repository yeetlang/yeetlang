"""
Yeet dynamic completions.
When the cursor is inside [varName ...], infer varName's type from the current
file's variable declarations and offer that type's known selectors.
"""

import sublime
import sublime_plugin
import re

# ── Selector catalogue ────────────────────────────────────────────────────────
# Keyed by Yeet type name. Each entry is a list of (trigger, snippet) pairs.
# trigger  = what shows in the completion list
# snippet  = tab-stop content inserted inside the message brackets

_COMPLETIONS = {
    'Window': [
        ('run',                     'run'),
        ('close',                   'close'),
        ('setBackground:',          'setBackground:"${1:#1a1a2e}"'),
        ('setMinSize:height:',      'setMinSize:${1:400} height:${2:300}'),
        ('addChild:flexX:flexY:flexW:flexH:',
                                    'addChild:${1:child} flexX:${2:0.0} flexY:${3:0.0} flexW:${4:1.0} flexH:${5:1.0}'),
        ('addChild:atX:y:width:height:',
                                    'addChild:${1:child} atX:${2:0} y:${3:0} width:${4:200} height:${5:40}'),
        ('onKey:with:do:',          'onKey:@(UIEvent)${1:event} with:<${2:self}> do:{\n\t${3:String key = $1.stringValue;}\n\t${0}\n}'),
        ('onRightClick:with:do:',   'onRightClick:@(UIEvent)${1:_} with:<${2:self}> do:{\n\t${0}\n}'),
        ('showContextMenu:',        'showContextMenu:${1:menu}'),
        ('renderToPng:',            'renderToPng:"${1:output.png}"'),
        ('pixelAt:y:',              'pixelAt:${1:x} y:${2:y}'),
        ('fireClick:y:',            'fireClick:${1:x} y:${2:y}'),
    ],
    'VerticalList': [
        ('init',            'init'),
        ('addChild:',       'addChild:${1:child}'),
        ('setPadding:',     'setPadding:${1:16}'),
        ('setGap:',         'setGap:${1:8}'),
        ('applyRole:',      'applyRole:"${1:panel}"'),
        ('clearChildren',   'clearChildren'),
    ],
    'HorizontalList': [
        ('init',            'init'),
        ('addChild:',       'addChild:${1:child}'),
        ('setPadding:',     'setPadding:${1:16}'),
        ('setGap:',         'setGap:${1:8}'),
        ('applyRole:',      'applyRole:"${1:toolbar}"'),
    ],
    'Button': [
        ('init',                        'init'),
        ('initWithLabel:',              'initWithLabel:"${1:Click Me}"'),
        ('applyRole:',                  'applyRole:"${1:primary}"'),
        ('setText:',                    'setText:${1:label}'),
        ('setEnabled:',                 'setEnabled:${1:true}'),
        ('setVisible:',                 'setVisible:${1:true}'),
        ('onClick:with:do:',            'onClick:@(UIEvent)${1:_} with:<${2:self}> do:{\n\t${0}\n}'),
    ],
    'Label': [
        ('initWithText:',       'initWithText:"${1:Label}"'),
        ('initWithText:align:', 'initWithText:"${1:Label}" align:${2:1}'),
        ('applyRole:',          'applyRole:"${1:heading}"'),
        ('setText:',            'setText:${1:text}'),
        ('setColor:',           'setColor:"${1:#e8e8f0}"'),
    ],
    'TextInput': [
        ('init',                'init'),
        ('setText:',            'setText:${1:text}'),
        ('getText',             'getText'),
        ('setPlaceholder:',     'setPlaceholder:"${1:placeholder}"'),
        ('handleKey:',          'handleKey:${1:key}'),
    ],
    'MultiLineTextInput': [
        ('init',                'init'),
        ('setText:',            'setText:${1:text}'),
        ('getText',             'getText'),
        ('setPlaceholder:',     'setPlaceholder:"${1:placeholder}"'),
    ],
    'ScrollView': [
        ('init',                    'init'),
        ('setChild:',               'setChild:${1:child}'),
        ('setOrientation:',         'setOrientation:"${1:horizontal}"'),
        ('setContentHeight:',       'setContentHeight:${1:1000}'),
        ('setMinWidth:height:',     'setMinWidth:${1:400} height:${2:200}'),
        ('scrollTo:',               'scrollTo:${1:0}'),
        ('kick:',                   'kick:${1:1}'),
    ],
    'Image': [
        ('initWithFile:',   'initWithFile:${1:imgPath}'),
        ('setScaleMode:',   'setScaleMode:"${1:fit}"'),
        ('applyRole:',      'applyRole:"${1:image}"'),
    ],
    'ProgressBar': [
        ('init',            'init'),
        ('setValue:',       'setValue:${1:0.5}'),
        ('applyRole:',      'applyRole:"${1:progressBar}"'),
    ],
    'Checkbox': [
        ('initWithLabel:',  'initWithLabel:"${1:Label}"'),
        ('setChecked:',     'setChecked:${1:true}'),
    ],
    'Dropdown': [
        ('init',            'init'),
        ('addItem:',        'addItem:"${1:Option}"'),
        ('setPlaceholder:', 'setPlaceholder:"${1:Select...}"'),
        ('selectedIndex',   'selectedIndex'),
    ],
    'TabView': [
        ('init',            'init'),
        ('addTab:panel:',   'addTab:"${1:Tab}" panel:${2:panel}'),
        ('setActive:',      'setActive:${1:0}'),
    ],
    'StatusBar': [
        ('init',                'init'),
        ('setText:',            'setText:${1:text}'),
        ('addSection:',         'addSection:"${1:section}"'),
        ('setMsgKey:',          'setMsgKey:"${1:topic}"'),
        ('setSectionAt:msgKey:', 'setSectionAt:${1:0} msgKey:"${2:topic}"'),
        ('applyRole:',          'applyRole:"${1:statusBar}"'),
    ],
    'ContextMenu': [
        ('init',            'init'),
        ('addItem:itemKey:', 'addItem:"${1:Action}" itemKey:"${2:topic}"'),
        ('addSeparator',    'addSeparator'),
        ('clear',           'clear'),
    ],
    'MenuBar': [
        ('init',        'init'),
        ('addMenu:',    'addMenu:${1:menu}'),
    ],
    'Menu': [
        ('initWithTitle:',              'initWithTitle:"${1:File}"'),
        ('addItem:itemKey:',             'addItem:"${1:Open}" itemKey:"${2:file.open}"'),
        ('addItem:itemKey:shortcut:',    'addItem:"${1:Save}" itemKey:"${2:file.save}" shortcut:"${3:Ctrl+S}"'),
        ('addSeparator',                'addSeparator'),
    ],
    'ControlBus': [
        ('publish:payload:',            'publish:"${1:topic}" payload:"${2:payload}"'),
        ('subscribe:',                  'subscribe:@(ControlBusPacket)${1:msg} do:{\n\t${0}\n}'),
        ('subscribe:closureHandler:',
         'subscribe:"${1:topic}" closureHandler:@(ControlBusPacket)${2:msg} with:<${3:self}> do:{\n\t${0}\n}'),
        ('subscribe:handler:',          'subscribe:"${1:topic}" handler:${2:self}'),
    ],
    'HTTP': [
        ('get:',                'get:"${1:https://example.com}"'),
        ('get:headers:',        'get:"${1:url}" headers:${2:headers}'),
        ('post:body:',          'post:"${1:url}" body:${2:body}'),
        ('post:body:headers:',  'post:"${1:url}" body:${2:body} headers:${3:headers}'),
        ('put:body:',           'put:"${1:url}" body:${2:body}'),
        ('delete:',             'delete:"${1:url}"'),
    ],
    'HTTPResponse': [
        ('status',  'status'),
        ('body',    'body'),
        ('ok',      'ok'),
    ],
    'DB': [
        ('open:',           'open:"${1:database.db}"'),
        ('execute:',        'execute:"${1:CREATE TABLE ...}"'),
        ('query:',          'query:"${1:SELECT * FROM t}"'),
        ('query:params:',   'query:"${1:SELECT * FROM t WHERE id=?}" params:${2:params}'),
        ('affectedRows',    'affectedRows'),
    ],
    'DBRow': [
        ('text:',   'text:"${1:column}"'),
        ('int:',    'int:"${1:column}"'),
        ('float:',  'float:"${1:column}"'),
        ('bool:',   'bool:"${1:column}"'),
    ],
    'MySQLDB': [
        ('connectFromConfig:', 'connectFromConfig:${1:config}'),
        ('execute:',           'execute:"${1:SQL}"'),
        ('query:',             'query:"${1:SELECT ...}"'),
    ],
    'File': [
        ('read:',           'read:"${1:path}"'),
        ('write:content:',  'write:"${1:path}" content:${2:text}'),
        ('exists:',         'exists:"${1:path}"'),
        ('list:',           'list:"${1:directory}"'),
        ('delete:',         'delete:"${1:path}"'),
        ('copy:to:',        'copy:"${1:src}" to:"${2:dst}"'),
    ],
    'OS': [
        ('args',                'args'),
        ('argsString',          'argsString'),
        ('currentDirectory',    'currentDirectory'),
        ('env:',                'env:"${1:HOME}"'),
        ('run:',                'run:"${1:command}"'),
    ],
    'Console': [
        ('stdout',  'stdout'),
        ('stderr',  'stderr'),
        ('stdin',   'stdin'),
    ],
    'ThemeRegistry': [
        ('loadFromFile:', 'loadFromFile:"themes/${1:dark_theme.json}"'),
    ],
    'Sockets': [
        ('listenOnPort:',       'listenOnPort:${1:8080}'),
        ('accept',              'accept'),
        ('readLine',            'readLine'),
        ('readBytes:',          'readBytes:${1:1024}'),
        ('writeString:',        'writeString:${1:response}'),
        ('writeBytes:',         'writeBytes:${1:bytes}'),
        ('close',               'close'),
    ],
    'BackgroundTimer': [
        ('initWithInterval:handler:', 'initWithInterval:${1:1000} handler:${2:handler}'),
        ('cancel',                    'cancel'),
    ],
    'StringBuilder': [
        ('init',        'init'),
        ('append:',     'append:${1:text}'),
        ('toString',    'toString'),
        ('length',      'length'),
        ('clear',       'clear'),
    ],
    'Array': [
        ('initWithType:',   'initWithType:${1:String}'),
        ('append:',         'append:${1:item}'),
        ('at:',             'at:${1:0}'),
        ('set:at:',         'set:${1:value} at:${2:0}'),
        ('count',           'count'),
        ('removeAt:',       'removeAt:${1:0}'),
        ('contains:',       'contains:${1:item}'),
    ],
    'Map': [
        ('init',        'init'),
        ('set:for:',    'set:${1:value} for:"${2:key}"'),
        ('get:',        'get:"${1:key}"'),
        ('has:',        'has:"${1:key}"'),
        ('keys',        'keys'),
        ('remove:',     'remove:"${1:key}"'),
    ],
    'DataTree': [
        ('init',        'init'),
        ('at:',         'at:"${1:path}"'),
        ('set:at:',     'set:${1:value} at:"${2:path}"'),
        ('has:',        'has:"${1:path}"'),
        ('keys',        'keys'),
        ('stringValue', 'stringValue'),
        ('intValue',    'intValue'),
        ('floatValue',  'floatValue'),
    ],
}

# ── Variable type inference ───────────────────────────────────────────────────

_VAR_DECL = re.compile(r'^\s*([\w]+)\s+(\w+)\s*=')

def _infer_types(view):
    """Scan the current file for variable declarations and return {name: type}."""
    types = {}
    text = view.substr(sublime.Region(0, min(view.size(), 50_000)))
    for line in text.splitlines():
        m = _VAR_DECL.match(line)
        if m:
            type_name, var_name = m.group(1), m.group(2)
            if type_name[0].isupper():  # Yeet types are CamelCase
                types[var_name] = type_name
    return types


# ── Completion provider ───────────────────────────────────────────────────────

class YeetCompletionProvider(sublime_plugin.EventListener):

    def on_query_completions(self, view, prefix, locations):
        if not view.match_selector(locations[0], 'source.yeet'):
            return None

        pt = locations[0]
        line_start = view.line(pt).begin()
        line_text  = view.substr(sublime.Region(line_start, pt))

        # Are we inside a message send: [someVar ...]?
        m = re.search(r'\[(\w+)\s+\w*$', line_text)
        if not m:
            return None

        receiver  = m.group(1)
        var_types = _infer_types(view)
        recv_type = var_types.get(receiver)

        # Also handle class-level messages like [Window init...]
        if not recv_type and receiver[0].isupper():
            recv_type = receiver

        if not recv_type or recv_type not in _COMPLETIONS:
            return None

        completions = [
            sublime.CompletionItem(
                trigger=trigger,
                completion=snippet,
                completion_format=sublime.COMPLETION_FORMAT_SNIPPET,
                kind=(sublime.KIND_FUNCTION
                      if ':' in trigger else sublime.KIND_VARIABLE),
                annotation=recv_type,
                details=f'<code>[{receiver} {trigger}]</code>',
            )
            for trigger, snippet in _COMPLETIONS[recv_type]
        ]
        return sublime.CompletionList(
            completions,
            flags=sublime.INHIBIT_WORD_COMPLETIONS | sublime.INHIBIT_EXPLICIT_COMPLETIONS,
        )

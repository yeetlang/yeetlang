"""
Yeet debugging in Sublime Text.

Sublime Text has no debugger UI of its own; the one people use is the
**Debugger** package (daveleroy/SublimeDebugger, on Package Control as
"Debugger"), a Debug Adapter Protocol client. This file teaches it one more
adapter type, `yeet`, whose debug adapter is the Yeet debugger itself:

    <yeet_path> debug --dap

— a DAP server on stdin/stdout that builds the program it is asked to debug. So
the Debugger package's own UI (breakpoints in the gutter, the call stack, the
variables panel, hovers, step / continue / pause) works on Yeet programs, with
Yeet frames, Yeet names and Yeet values.

Nothing here runs unless the Debugger package is installed: without it this
file does nothing, and the rest of the Yeet package is unaffected.

A launch configuration lives in the project file, under `debugger_configurations`
("Debugger: Add Configuration" inserts one of the snippets below):

    {
        "name": "Yeet: debug this file",
        "type": "yeet",
        "request": "launch",
        "program": "${file}",
        "cwd": "${folder}",
    }

Fields: `program` (a .yeet file to build and debug, or a built binary), `target`
(instead: a target name from yeet.json), `cwd` (alone: the project there, its
default target), `args`, `stopOnEntry`, `build` (false: debug `program` as the
binary it is).

The `yeet` binary is found the way the linter and the build system find it: the
`yeet_path` setting (see Yeet.sublime-settings).
"""

import os
import shutil

from .yeet_plugin import _yeet_bin

ADAPTER_TYPE = 'yeet'
DOCS = 'https://yeet-lang.org'

SNIPPETS = [
    {
        'label': 'Yeet: debug this file',
        'description': 'Build the .yeet file in the active view and debug it',
        'body': {
            'name': 'Yeet: debug this file',
            'type': ADAPTER_TYPE,
            'request': 'launch',
            # `\\$` keeps the variable literal when the Debugger package inserts
            # the snippet; the project file ends up with "${file}".
            'program': '\\${file}',
            'cwd': '\\${folder}',
        },
    },
    {
        'label': 'Yeet: debug the project',
        'description': "Build the project's default target (yeet.json) and debug it",
        'body': {
            'name': 'Yeet: debug the project',
            'type': ADAPTER_TYPE,
            'request': 'launch',
            'cwd': '\\${folder}',
        },
    },
]

SCHEMA = {
    'launch': {
        'properties': {
            'program': {
                'type': 'string',
                'description': 'A .yeet file to build and debug, or an already-built binary. '
                               'Omit (with no target) to debug the project in cwd.',
            },
            'target': {
                'type': 'string',
                'description': 'A target name from yeet.json, instead of program.',
            },
            'cwd': {
                'type': 'string',
                'description': 'The directory to build and run in.',
            },
            'args': {
                'type': 'array',
                'items': {'type': 'string'},
                'description': "The program's arguments.",
            },
            'stopOnEntry': {
                'type': 'boolean',
                'description': "Stop on the program's first Yeet line.",
            },
            'build': {
                'type': 'boolean',
                'description': 'false: debug `program` as the binary it is, without building.',
            },
        },
    },
}


def adapter_command():
    """The debug adapter's command line: the yeet CLI, as a DAP server."""
    return [_yeet_bin(), 'debug', '--dap']


def working_directory(configuration):
    """Where to start the adapter: the configuration's cwd, else beside the program.
    None lets the Debugger package use the window's folder."""
    cwd = configuration.get('cwd')
    if cwd and os.path.isdir(cwd):
        return cwd
    program = configuration.get('program')
    if program and os.path.isdir(os.path.dirname(program)):
        return os.path.dirname(program)
    return None


def register():
    """Add the `yeet` adapter type to the Debugger package. Returns the adapter
    class, or None when the Debugger package is not installed."""
    try:
        from Debugger.modules import dap
    except Exception:
        return None

    # A reload of this file must replace the adapter, not add a second one.
    previous = dap.Adapter.registered_types.get(ADAPTER_TYPE)
    if previous is not None:
        dap.Adapter.registered[:] = [a for a in dap.Adapter.registered if a is not previous]
        dap.Adapter.registered_types.pop(ADAPTER_TYPE, None)

    class Yeet(dap.Adapter):
        type = ADAPTER_TYPE
        docs = DOCS

        async def start(self, console, configuration):
            command = adapter_command()
            if not (os.path.isfile(command[0]) or shutil.which(command[0])):
                raise dap.Error('`yeet` not found — check yeet_path in the Yeet settings '
                                '(Preferences > Package Settings > Yeet)')

            def stderr(data):
                console.log('stderr', data)

            return dap.StdioTransport(command, cwd=working_directory(configuration), stderr=stderr)

        async def configuration_resolve(self, configuration):
            # The debugger builds and runs in `cwd`; without one, beside the program.
            if not configuration.get('cwd'):
                where = working_directory(configuration)
                if where:
                    configuration['cwd'] = where
            return configuration

        @property
        def configuration_snippets(self):
            # A fresh copy each time: the Debugger package edits a snippet's body
            # in place when it formats it.
            return [dict(snippet, body=dict(snippet['body'])) for snippet in SNIPPETS]

        @property
        def configuration_schema(self):
            return {request: dict(value, properties=dict(value['properties'])) for request, value in SCHEMA.items()}

    return Yeet


def plugin_loaded():
    register()

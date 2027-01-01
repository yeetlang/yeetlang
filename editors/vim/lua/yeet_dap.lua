-- Yeet debugging for Neovim, through nvim-dap (https://github.com/mfussenegger/nvim-dap).
--
-- Installed with this plugin (editors/vim/install.sh) as lua/yeet_dap.lua. Call it once
-- from your config, after nvim-dap is loaded:
--
--     require('yeet_dap')
--
-- or just paste the two tables below into your own config.
--
-- The debug adapter is the Yeet debugger itself: `yeet debug --dap` speaks the
-- Debug Adapter Protocol on stdin/stdout. It builds the program, so there is no
-- separate build step. It needs lldb installed (see check_deps.sh).

local dap = require('dap')

dap.adapters.yeet = {
  type = 'executable',
  command = 'yeet',                 -- the yeet CLI; give a full path if it is not on $PATH
  args = { 'debug', '--dap' },
}

dap.configurations.yeet = {
  {
    name = 'Yeet: debug this file',
    type = 'yeet',
    request = 'launch',
    program = '${file}',            -- the .yeet file in the current buffer
    cwd = '${workspaceFolder}',
    stopOnEntry = false,            -- true: stop on the program's first Yeet line
    args = {},
  },
  {
    name = 'Yeet: debug the project (default target of yeet.json)',
    type = 'yeet',
    request = 'launch',
    cwd = '${workspaceFolder}',     -- no program: the project in cwd, its default target
    args = {},
  },
}

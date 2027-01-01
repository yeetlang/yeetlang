# Writes Chain.yeet: a flat `++` chain of N operands. `yeet check` accepts N=300 and refuses N=350 as "nested too deeply".
import sys
n = int(sys.argv[1]) if len(sys.argv) > 1 else 350
open('Chain.yeet', 'w').write('class Main { + (void) main { String s = "a"' + ' ++ "a"' * n + '; [[Console stdout] writeLine:s]; } }\n')

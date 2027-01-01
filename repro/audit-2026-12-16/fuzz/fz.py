import sys, os, re, random, io, glob, traceback, time, contextlib
sys.path.insert(0, '' + os.environ['YEET_ROOT'] + '/platform')
sys.setrecursionlimit(3000)
from transpiler import yeetc
seed = int(sys.argv[1]); budget = float(sys.argv[2])
rng = random.Random(seed)
corpus = []
for pat in ['' + os.environ['YEET_ROOT'] + '/platform/modules/Yeet.Core/tests/*.yeet', '' + os.environ['YEET_ROOT'] + '/platform/transpiler/tests/parser/inputs/*.yeet',
            '' + os.environ['YEET_ROOT'] + '/repro/**/*.yeet', '' + os.environ['YEET_ROOT'] + '/demos/*.yeet']:
    for p in glob.glob(pat, recursive=True):
        try:
            s = open(p, encoding='utf-8').read()
            if len(s) < 6000: corpus.append(s)
        except Exception: pass
TOK = re.compile(r'\$?"(?:\\.|[^"\\])*"|[A-Za-z_][A-Za-z0-9_]*|\d+(?:\.\d+)?|\+\+|&&|\|\||==|!=|<=|>=|<<|>>|\?\?|\.\?|\s+|.', re.S)
KW = "class enum protocol extend const readonly computed private protected weak strong init self super if else match guard try catch throw return break continue repeat until unchecked in as do with import void true false null".split()
PUNCT = list("[](){}<>.,:;?@$_#+-*/%!~&|^=") + ['++','??','.?','@[','$"','"']
def mutate(src):
    toks = TOK.findall(src)
    idx = [i for i,t in enumerate(toks) if not t.isspace()]
    if not idx: return src
    for _ in range(rng.choice([1,1,1,2,3])):
        i = rng.choice(idx); op = rng.randrange(10)
        t = toks[i]
        if op == 0: toks[i] = ''
        elif op == 1: toks[i] = t + ' ' + t
        elif op == 2:
            j = rng.choice(idx); toks[i], toks[j] = toks[j], toks[i]
        elif op == 3: toks[i] = rng.choice(KW)
        elif op == 4: toks[i] = rng.choice(PUNCT)
        elif op == 5 and t[:1].isalpha(): toks[i] = t[0].swapcase() + t[1:]
        elif op == 6: toks[i] = toks[rng.choice(idx)]
        elif op == 7: toks[i] = rng.choice(['Int','String','Float','Bool','Array','Map','Set','Int?','self','null','Main','x','Array#Int','Map#String','9223372036854775808','0x','1.','"\\q"','$"{', '$"{}"', '{{'])
        elif op == 8:
            j = rng.choice(idx); a,b = sorted((i,j))
            if b - a < 40: toks[a:b] = []
            idx = [k for k,tt in enumerate(toks) if tt and not tt.isspace()]
            if not idx: break
        else: toks[i] = t + rng.choice(PUNCT)
    return ''.join(toks)
seen = {}
t0 = time.time(); n = 0; clean = 0; ok = 0
os.makedirs('crashes', exist_ok=True); os.makedirs('accepted', exist_ok=True)
path = f'./Case{seed}.yeet'
while time.time() - t0 < budget:
    src = mutate(rng.choice(corpus)); n += 1
    open(path, 'w', encoding='utf-8').write(src)
    buf = io.StringIO()
    try:
        with contextlib.redirect_stderr(buf), contextlib.redirect_stdout(buf):
            yeetc._parse_and_codegen(path)
        ok += 1
        if ok % 4 == 0 and ok // 4 <= 150: open(f'accepted/s{seed}_{ok}.yeet','w').write(src)
    except SystemExit:
        clean += 1
    except RecursionError:
        clean += 1
    except BaseException as e:
        tb = traceback.extract_tb(e.__traceback__)
        fr = tb[-1]
        key = f'{type(e).__name__} @ {os.path.basename(fr.filename)}:{fr.lineno} in {fr.name}'
        if key not in seen:
            seen[key] = (str(e)[:160], src)
            open(f'crashes/s{seed}_{len(seen)}.yeet', 'w').write(src)
            open(f'crashes/s{seed}_{len(seen)}.txt', 'w').write(key + '\n' + ''.join(traceback.format_exception(e))[-3000:])
print(f'seed {seed}: {n} cases, {ok} accepted, {clean} clean diagnostics, {len(seen)} distinct internal errors')
for k,(m,_) in seen.items(): print('  ', k, '|', m)

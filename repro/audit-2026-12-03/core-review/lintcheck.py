import random, subprocess, sys
import os; sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'platform', 'transpiler'))
import regex_lint
random.seed(int(sys.argv[2]) if len(sys.argv) > 2 else 5)
atoms = ["a", "b", "x", "1", "=", " ", r"\d", r"\w", r"\s", ".", "[ab]", "[^a]", r"[\w=]"]
quants = ["", "", "", "", "*", "+", "?", "*?", "+?", "{2,}", "{1,3}"]
def seq(d):
    out = ""
    for _ in range(random.randint(1, 3)):
        r = random.random()
        if d < 2 and r < 0.18: a = "(?:" + alt(d + 1) + ")"
        elif d < 2 and r < 0.26: a = "(" + alt(d + 1) + ")"
        else: a = random.choice(atoms)
        out += a + random.choice(quants)
    return out
def alt(d):
    return "|".join(seq(d) for _ in range(1 if random.random() < 0.6 else random.randint(2, 3)))
pats = sorted({alt(0) for _ in range(int(sys.argv[1]) if len(sys.argv) > 1 else 3000)})
out = subprocess.run([os.environ.get('QUAD', './quad')], input="\n".join(pats) + "\n", capture_output=True, text=True, timeout=3000).stdout
tp = fp = fn = tn = 0; fps = []; fns = []
for line in out.splitlines():
    verdict, pat = line.split("\t", 1)
    if verdict == "ERR": continue
    flagged = regex_lint.slow_all_matches(pat) is not None
    if verdict == "QUAD" and flagged: tp += 1
    elif verdict == "QUAD": fn += 1; fns.append(pat)
    elif flagged: fp += 1; fps.append(pat)
    else: tn += 1
print(f"{tp+fp+fn+tn} patterns: measured slow {tp+fn} (warned about {tp}, missed {fn}); measured fine {fp+tn} (warned about {fp} anyway)")
print("missed:", sorted(fns, key=len)[:14])
print("warned but measured fine:", sorted(fps, key=len)[:14])

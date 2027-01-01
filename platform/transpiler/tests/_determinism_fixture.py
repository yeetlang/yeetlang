"""The sample project the output-determinism suites build at several locations."""
import os

_HERE = os.path.dirname(os.path.abspath(__file__))
YEETC = os.path.join(os.path.dirname(_HERE), "yeetc.py")
PLATFORM = os.path.dirname(os.path.dirname(_HERE))

FILES = {
    "yeet.json": '{\n  "name": "detsample",\n  "namespace": "Det",\n  "version": "0.1.0",\n  "src": "src",\n'
                 '  "tests": "tests",\n  "targets": { "_": { "input": "main.yeet", "output": "detsample" } }\n}\n',
    "src/Worker.yeet": (
        "// yeet:allow-multiclass\n"
        "class BoomError : Exception { }\n\n"
        "class Worker {\n"
        "    Int count;\n"
        "    - init { self.count = 0; }\n"
        "    - (Int) bump:(Int)n {\n"
        "        self.count = self.count + n;\n"          # line 8
        "        return self.count;\n"
        "    }\n"
        "    - (void) risky {\n"
        '        throw [BoomError initWithMessage:"boom"];\n'
        "    }\n"
        "    computed Int twice {\n"
        "        get { return self.count * 2; }\n"
        "    }\n"
        "}\n"),
    "main.yeet": (
        "import Det: Worker, BoomError;\n\n"
        "class Main {\n"
        "    + (Int) main {\n"
        "        Worker w = [Worker init];\n"
        "        [w bump:3];\n"                            # line 6
        "        Array xs = @[1, 2, 3];\n"
        '        [xs forEach:@(Int)x do:{ [[Console stdout] writeLine:$"x={x}"]; }];\n'
        "        try {\n"
        "            [w risky];\n"
        "        } catch:(BoomError)e {\n"
        "            [[Console stdout] writeLine:e.message];\n"   # line 12
        "        }\n"
        '        [[Console stdout] writeLine:$"{w.twice}"];\n'
        "        return 0;\n"
        "    }\n"
        "}\n"),
}
BUMP_LINE = 8          # src/Worker.yeet: `self.count = self.count + n;`
CATCH_LINE = 12        # main.yeet: the catch body


def write_project(root):
    for rel, text in FILES.items():
        path = os.path.join(root, *rel.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)
    return root

#!/usr/bin/env python3
"""Mutation fuzzer for osdatagen.

Mutates the files in test/tree (plus test/config) with C-preprocessor and
Kconfig fragments, runs an ASan/UBSan build in host mode on the result, and
reports crashes, sanitizer errors and invalid JSON output.

    make debug
    python3 tools/fuzz.py SEED ITERATIONS [path/to/osdatagen-debug]

Failing inputs are kept in a temporary directory whose path is printed.
"""
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
seed, iters = int(sys.argv[1]), int(sys.argv[2])
binary = os.path.abspath(sys.argv[3]) if len(sys.argv) > 3 else os.path.join(REPO, "osdatagen-debug")
work = tempfile.mkdtemp(prefix="osdatagen-fuzz-")

seeds = []
for root, _, files in os.walk(os.path.join(REPO, "test", "tree")):
    for f in files:
        with open(os.path.join(root, f), "rb") as fh:
            seeds.append(fh.read())
with open(os.path.join(REPO, "test", "config"), "rb") as fh:
    seeds.append(fh.read())

tokens = [b"#if ", b"#ifdef X\n", b"#endif\n", b"#else\n", b"#elif 1\n", b"/*", b"*/", b"//", b"\\\n", b"\\",
          b"\"", b"'", b"{", b"}", b"(", b")", b";", b"=", b"typedef ", b"struct ", b"enum ",
          b"#define __NR_a __NR_b\n", b"SYSCALL_DEFINE3(", b"\n", b"\r\n", b"\xff", b"::", b"[[", b"]]",
          b"template <", b"config X\n", b"\thelp\n", b"  ", b"\t"]
names = ["a.c", "b.h", "Kconfig", "include/uapi/asm-generic/unistd.h", "sys/syscall.h", "c.cpp"]

random.seed(seed)
bad = 0
case = os.path.join(work, "case")
for it in range(iters):
    shutil.rmtree(case, ignore_errors=True)
    tree = os.path.join(case, "tree")
    os.makedirs(os.path.join(tree, "include", "uapi", "asm-generic"))
    os.makedirs(os.path.join(tree, "sys"))
    for nm in names:
        b = bytearray(random.choice(seeds))
        for _ in range(random.randint(1, 30)):
            op = random.random()
            pos = random.randint(0, len(b))
            if op < 0.4:
                b[pos:pos] = random.choice(tokens)
            elif op < 0.6 and b:
                del b[pos:pos + random.randint(1, 20)]
            elif op < 0.8 and b:
                b[min(pos, len(b) - 1)] = random.randint(1, 255)
            else:
                s = random.randint(0, len(b))
                e = min(len(b), s + random.randint(1, 200))
                b[pos:pos] = b[s:e]
        if random.random() < 0.3:
            b = b[:random.randint(0, len(b))]
        with open(os.path.join(tree, nm), "wb") as fh:
            fh.write(bytes(b))
    with open(os.path.join(case, "cfg"), "wb") as fh:
        fh.write(random.choice(seeds))
    env = dict(os.environ, UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1", ASAN_OPTIONS="detect_leaks=0")
    out = os.path.join(case, "out")
    p = subprocess.run([binary, "-q", "--target", "T", "--target-arch", "aarch64", "-s", "t=" + tree,
                        "-c", os.path.join(case, "cfg"), "-o", out,
                        "--max-chunk", str(random.choice([65536, 50, 7]))],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60, env=env)
    err = p.stderr.decode("utf-8", "replace")
    problem = p.returncode != 0 or "runtime error" in err or "AddressSanitizer" in err
    if not problem:
        for f in os.listdir(out):
            path = os.path.join(out, f)
            try:
                with open(path, encoding="utf-8") as fh:
                    if f.endswith(".jsonl"):
                        for line in fh:
                            json.loads(line)
                    else:
                        json.load(fh)
            except Exception as ex:
                problem, err = True, "JSON: %s %s" % (f, ex)
    if problem:
        bad += 1
        keep = os.path.join(work, "crash_%d_%d" % (seed, it))
        shutil.copytree(case, keep)
        print("PROBLEM", it, p.returncode, err[:600], "->", keep)
        if bad > 3:
            break
shutil.rmtree(case, ignore_errors=True)
print("done", iters, "bad", bad, "work dir", work)

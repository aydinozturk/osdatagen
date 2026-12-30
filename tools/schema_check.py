#!/usr/bin/env python3
"""Check that a JSONL file has one consistent type per field.

Loaders such as pyarrow / Hugging Face `datasets` infer one column type per
field; a field that is a string in one row and a number in another breaks
them. Works on Python 3.6+ with the standard library only.

    python3 tools/schema_check.py out/raw.jsonl out/chat.jsonl ...
"""
import collections
import json
import sys


def tname(v):
    if v is None:
        return "null"
    if isinstance(v, bool):
        return "bool"
    if isinstance(v, int):
        return "int"
    if isinstance(v, float):
        return "float"
    if isinstance(v, str):
        return "str"
    if isinstance(v, list):
        return "list"
    return "object"


def walk(v, path, types):
    types[path].add(tname(v))
    if isinstance(v, dict):
        for k, x in v.items():
            walk(x, path + "." + k, types)
    elif isinstance(v, list):
        for x in v:
            walk(x, path + "[]", types)


status = 0
for fn in sys.argv[1:]:
    types = collections.defaultdict(set)
    count = collections.Counter()
    rows = 0
    with open(fn, encoding="utf-8") as fh:
        for line in fh:
            r = json.loads(line)
            rows += 1
            walk(r, "$", types)
            for k in (r.keys() if isinstance(r, dict) else ()):
                count[k] += 1
    bad = {p: t for p, t in types.items() if len(t - {"null"}) > 1}
    print("%s: %d rows, %d field paths, %s" % (fn, rows, len(types), "OK" if not bad else "TYPE CONFLICTS"))
    for p, t in sorted(bad.items()):
        print("   conflict %s: %s" % (p, sorted(t)))
    print("   top-level fields: " + ", ".join("%s(%d)" % (k, n) for k, n in sorted(count.items())))
    if bad:
        status = 1
sys.exit(status)

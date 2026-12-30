# Compare osdatagen's config-evaluated scan (eval) and first-branch scan (noeval)
# against gcc -E run with the kernel's own autoconf.h (ground truth for "compiled in").
import json, re, subprocess, sys, collections, os
root, out_eval, out_noeval, maxfiles = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
KINDS = {"function", "prototype", "struct", "union", "enum"}
def load(p):
    d = collections.defaultdict(set)
    for l in open(p, encoding="utf-8"):
        r = json.loads(l)
        if r["source"] == "code" and r["kind"] in KINDS and r["path"].endswith(".h") and not r["symbol"].startswith("enum{"):
            d[r["path"]].add((r["kind"], r["symbol"]))
    return d
E, N = load(out_eval + "/raw.jsonl"), load(out_noeval + "/raw.jsonl")
paths = sorted(p for p in set(E) | set(N) if E[p] != N[p] and p.startswith("include/linux/"))[:maxfiles]
gccinc = subprocess.check_output(["gcc", "-print-file-name=include"]).decode().strip()
flags = ["gcc", "-E", "-nostdinc", "-isystem", gccinc, "-D__KERNEL__", "-Iarch/arm64/include",
         "-Iarch/arm64/include/generated", "-Iinclude", "-Iarch/arm64/include/uapi",
         "-Iarch/arm64/include/generated/uapi", "-Iinclude/uapi", "-Iinclude/generated/uapi",
         "-include", "include/linux/kconfig.h", "-x", "c"]
res = collections.Counter(); ex = collections.defaultdict(list)
for p in paths:
    try:
        cpp = subprocess.run(flags + [p], cwd=root, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=60)
    except subprocess.TimeoutExpired:
        res["cpp_timeout"] += 1; continue
    if cpp.returncode != 0:
        res["cpp_failed_files"] += 1; continue
    res["files_checked"] += 1
    main, keep = [], False
    for line in cpp.stdout.decode("utf-8", "replace").splitlines():
        m = re.match(r'# \d+ "(.*)"', line)
        if m: keep = m.group(1).endswith(p); continue
        if keep: main.append(line)
    text = "\n".join(main)
    def present(kind, sym):
        if kind in ("struct", "union", "enum"):
            return re.search(r"\b%s\s+%s\s*\{" % (kind, re.escape(sym)), text) is not None or \
                   re.search(r"\}\s*%s\s*;" % re.escape(sym), text) is not None
        args = r"\s*\([^;{]*?\)[^;{]*?"
        if kind == "function":
            return re.search(r"\b%s%s\{" % (re.escape(sym), args), text) is not None
        return re.search(r"\b%s%s;" % (re.escape(sym), args), text) is not None
    for k, s in sorted(E[p] - N[p]):
        ok = present(k, s); res["eval_only_present_in_cpp" if ok else "eval_only_ABSENT_in_cpp"] += 1
        if not ok: ex["eval_only_absent"].append("%s %s %s" % (p, k, s))
    for k, s in sorted(N[p] - E[p]):
        ok = present(k, s); res["noeval_only_ABSENT_in_cpp" if not ok else "noeval_only_present_in_cpp"] += 1
        if ok: ex["noeval_only_present"].append("%s %s %s" % (p, k, s))
    for k, s in sorted(E[p] & N[p]):
        ok = present(k, s); res["both_present" if ok else "both_ABSENT_in_cpp"] += 1
        if not ok: ex["both_absent"].append("%s %s %s" % (p, k, s))
tot_e = sum(len(v) for v in E.values()); tot_n = sum(len(v) for v in N.values())
print(json.dumps({"header_symbols_eval": tot_e, "header_symbols_noeval": tot_n,
                  "files_with_difference": len([p for p in set(E) | set(N) if E[p] != N[p]]),
                  "sampled_files": len(paths), "result": res,
                  "examples": {k: v[:8] for k, v in ex.items()}}, indent=1))

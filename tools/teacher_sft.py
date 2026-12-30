#!/usr/bin/env python3
"""
teacher_sft.py - teacher-model stage of the security-SFT pipeline.

Reads records produced by the source backend (osdatagen `raw.jsonl`) and asks an
OpenAI-compatible *teacher* model to explain each function / struct / enum the way a
security reviewer would -- grounded ONLY in the code shown. Emits chat-format SFT JSONL:

    {"messages":[{"role":"system",...},{"role":"user",...},{"role":"assistant",...}],
     "meta":{...}}

The teacher is instructed not to invent vulnerabilities and to say so when the checks look
correct. That is an instruction, not a guarantee: review samples before training.
At most one SFT record per input record. Empty and cut-off answers are never written.

The code of every selected record is sent to the configured endpoint.

Configuration (environment):
  OPENAI_BASE_URL   e.g. https://host/v1                         (required)
  OPENAI_API_KEY    bearer token for the teacher endpoint        (required)
  TEACHER_MODEL     model name sent in the request               (required)
  DOMAIN            short label used verbatim in the system prompt, e.g.
                    "the Linux kernel networking stack (net/)"
                    (default: "the operating system this device runs")
  MAX_TOKENS        first answer budget per record, including any reasoning tokens;
                    doubled up to twice when an answer is cut off (default: 1536)
  KINDS             comma list of record kinds to label          (default: function,struct,enum)
  EXCLUDE_PREFIX    skip records whose path starts with this     (default: none)
  WORKERS           default worker count if not given on CLI     (default: 8)

Usage:
  teacher_sft.py RAW_JSONL OUT_JSONL [LIMIT] [WORKERS]
    RAW_JSONL   osdatagen raw.jsonl (the source backend's output)
    OUT_JSONL   SFT JSONL to append to
    LIMIT       stop after N new records this run (0 = all; default 0)
    WORKERS     concurrent teacher requests (default: $WORKERS or 8)

Resumable: re-running appends only records whose `meta.hash` is not already in
OUT_JSONL, so an interrupted run continues where it stopped. Safe to run detached
(nohup); progress goes to stderr and a final `DONE ...` line to stdout. Records that
failed, came back empty or stayed cut off are retried by the next run.

The teacher endpoint and key are read only from the environment; they are never written
to OUT_JSONL and never logged.
"""
import os, sys, json, time, urllib.request, ssl
from concurrent.futures import ThreadPoolExecutor, as_completed

BASE = os.environ["OPENAI_BASE_URL"].rstrip("/")
KEY = os.environ["OPENAI_API_KEY"]
MODEL = os.environ["TEACHER_MODEL"]
URL = BASE + "/chat/completions"
MAXTOK = int(os.environ.get("MAX_TOKENS", "1536"))
KINDS = set(os.environ.get("KINDS", "function,struct,enum").split(","))
EXCLUDE = os.environ.get("EXCLUDE_PREFIX", "")
DOMAIN = os.environ.get("DOMAIN", "the operating system this device runs")
CTX = ssl.create_default_context()

raw_path, out_path = sys.argv[1], sys.argv[2]
limit = int(sys.argv[3]) if len(sys.argv) > 3 else 0
workers = int(sys.argv[4]) if len(sys.argv) > 4 else int(os.environ.get("WORKERS", "8"))

# --- collect target records -------------------------------------------------
items = []
for line in open(raw_path):
    r = json.loads(line)
    if r.get("source") == "code" and r.get("kind") in KINDS:
        if EXCLUDE and r.get("path", "").startswith(EXCLUDE):
            continue
        items.append(r)

# --- resume: skip hashes already present in the output ----------------------
done = set()
if os.path.exists(out_path):
    for line in open(out_path):
        try:
            done.add(json.loads(line)["meta"]["hash"])
        except Exception:
            pass
items = [r for r in items if r["hash"] not in done]
if limit:
    items = items[:limit]

SYS = ("You are a security-audit assistant that reviews %s. "
       "Base every judgement strictly on the code in front of you." % DOMAIN)

PRE = ("You are building training data for a security-audit assistant for %s. "
       "Base every statement ONLY on the code shown. Do not invent facts, and do not "
       "claim a vulnerability unless the code clearly shows one; if the checks look "
       "correct, say so. Write concise plain prose (one or two short paragraphs), no "
       "section headers.\n\n" % DOMAIN)

UNTRUSTED = ("data from an untrusted source (incoming packets / sk_buff contents, "
             "socket or setsockopt input, netlink messages, ioctl arguments, "
             "copy_from_user, file or device input)")


def build(r):
    k, sym, path, code = r["kind"], r["symbol"], r["path"], r["code"]
    doc = r.get("doc", "")
    if k == "function":
        ask = ("Explain the function `%s` from `%s`: what it does and its role; its "
               "parameters and return value, flagging any parameter that carries %s; "
               "the memory handling visible in the code (allocations, frees, length or "
               "bounds checks, copy_from_user / pskb_may_pull, array indexing); and any "
               "locking, RCU, reference counting, and error or cleanup paths."
               % (sym, path, UNTRUSTED))
    elif k == "struct":
        ask = ("Explain the struct `%s` from `%s`: its role and what its fields "
               "represent. Point out any field that holds a length, size or count, a "
               "reference count, a lock, or data that may come from an untrusted source, "
               "since those matter for a security review. If it is a simple carrier with "
               "none of these, say so briefly." % (sym, path))
    else:
        ask = ("Explain the enum `%s` from `%s`: what its values represent and, if "
               "visible, where they are used. Keep it short." % (sym, path))
    extra = ("\nExisting source comment:\n%s\n" % doc) if doc else ""
    return PRE + ask + extra + "\n\n```c\n" + code + "\n```"


def userturn(r):
    return ("As a security reviewer, explain the %s `%s` from `%s` in %s -- what it does "
            "and any memory-safety, input-validation, locking or object-lifetime aspects "
            "visible in the code.\n\n```c\n%s\n```"
            % (r["kind"], r["symbol"], r["path"], r["os"], r["code"]))


def call_once(prompt, maxtok):
    """Return (answer, finish_reason); retries transport errors."""
    body = json.dumps({"model": MODEL,
                       "messages": [{"role": "user", "content": prompt}],
                       "temperature": 0.2, "max_tokens": maxtok}).encode()
    req = urllib.request.Request(URL, data=body, headers={
        "Content-Type": "application/json",
        "Authorization": "Bearer " + KEY,
        "User-Agent": "curl/7.58.0"})  # some proxies 403 the default urllib UA
    last = None
    for attempt in range(4):
        try:
            with urllib.request.urlopen(req, timeout=300, context=CTX) as resp:
                d = json.loads(resp.read().decode())
            c = d["choices"][0]
            return (c["message"].get("content") or "").strip(), c.get("finish_reason")
        except Exception as e:
            last = e
            time.sleep(2 * (attempt + 1))
    raise last


def call(prompt):
    """Ask the teacher, doubling the budget when the answer is cut off."""
    for budget in (MAXTOK, MAXTOK * 2, MAXTOK * 4):
        ans, reason = call_once(prompt, budget)
        if reason != "length":
            return ans, False
    return ans, True


def work(r):
    try:
        ans, cut = call(build(r))
    except Exception as e:
        return ("err", r["hash"], str(e)[:140])
    if cut:
        return ("cut", r["hash"], None)
    if not ans or len(ans) < 20:
        return ("empty", r["hash"], None)
    rec = {"messages": [{"role": "system", "content": SYS},
                        {"role": "user", "content": userturn(r)},
                        {"role": "assistant", "content": ans}],
           "meta": {"source": "code", "kind": r["kind"], "symbol": r["symbol"],
                    "path": r["path"], "os": r["os"], "hash": r["hash"],
                    "cond": r.get("cond", ""), "pp": r.get("pp", ""),
                    "license": r.get("license", ""), "teacher": MODEL,
                    "mentions_symbol": bool(r["symbol"] in ans)}}
    return ("ok", r["hash"], rec)


def main():
    ok = err = empty = cut = nosym = 0
    t0 = time.time()
    total = len(items)
    sys.stderr.write("teacher_sft: %d records to label (workers=%d, model=%s)\n"
                     % (total, workers, MODEL))
    out = open(out_path, "a")
    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = [ex.submit(work, r) for r in items]
        for i, fu in enumerate(as_completed(futs), 1):
            st, h, pl = fu.result()
            if st == "ok":
                ok += 1
                if not pl["meta"]["mentions_symbol"]:
                    nosym += 1
                out.write(json.dumps(pl, ensure_ascii=False) + "\n")
                out.flush()
            elif st == "empty":
                empty += 1
            elif st == "cut":
                cut += 1
            else:
                err += 1
                sys.stderr.write("ERR %s %s\n" % (h, pl))
            if i % 100 == 0 or i == total:
                el = time.time() - t0
                rate = i / el if el else 0
                sys.stderr.write("[%d/%d] ok=%d err=%d empty=%d cut=%d nosym=%d %.0fs %.2f/s "
                                 "eta=%.1fh\n" % (i, total, ok, err, empty, cut, nosym, el,
                                                  rate, (total - i) / rate / 3600 if rate else 0))
    out.close()
    print("DONE ok=%d err=%d empty=%d cut=%d nosym=%d %.0fs out=%s this_run=%d"
          % (ok, err, empty, cut, nosym, time.time() - t0, out_path, total))


if __name__ == "__main__":
    main()

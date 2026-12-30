#!/bin/sh
# Runs osdatagen in host mode on the synthetic tree in test/tree and checks
# a few facts that exercise the chunker, the #if evaluator, Kconfig and the
# syscall resolver. Usage: sh test/check.sh [path/to/osdatagen]
BIN=${1:-./osdatagen}
cd "$(dirname "$0")/.." || exit 1
OUT=test/out
rm -rf "$OUT"
"$BIN" -q --target TestOS --target-release 1.0 --target-arch aarch64 \
       -s kernel=test/tree -c test/config -o "$OUT" || { echo "FAIL: osdatagen exited with $?"; exit 1; }

fail=0
has()  { grep -q -- "$2" "$OUT/$1" || { echo "FAIL: expected $3"; fail=1; }; }
hasnt(){ grep -q -- "$2" "$OUT/$1" && { echo "FAIL: unexpected $3"; fail=1; }; }

has   manifest.json '"records": 21'                                   "21 records in total"
has   raw.jsonl '"symbol":"sample_cpu".*"cond":"defined(CONFIG_SAMPLE_SMP)","pp":"resolved"' "SMP branch of sample_cpu, resolved"
hasnt raw.jsonl 'return 0; }'                                         "uniprocessor branch of sample_cpu"
has   raw.jsonl '"symbol":"sample_mod_fn".*"pp":"resolved"'           "IS_ENABLED(CONFIG_SAMPLE_MOD) resolved as true"
hasnt raw.jsonl '"symbol":"maybe_fn"'                                 "maybe_fn (unknown CONFIG_ symbol in a closed config)"
hasnt raw.jsonl '"symbol":"dead_code"'                                "dead_code inside #if 0"
has   raw.jsonl '"symbol":"after_macro"'                              "after_macro after a macro call with no semicolon"
has   raw.jsonl '"symbol":"fcntl".*"number":"25"'                     "fcntl resolved to 25 through __NR3264_fcntl"
has   raw.jsonl '"symbol":"CONFIG_SAMPLE_SMP".*"value":"y"'           "CONFIG_SAMPLE_SMP=y joined with its help text"
has   raw.jsonl '"symbol":"CONFIG_SAMPLE_OFF".*"value":"n"'           "CONFIG_SAMPLE_OFF=n"
has   manifest.json '"foreign_arch":2'                                "foreign arch/x86 files skipped"
for f in raw pretrain chat prompt; do
  [ -s "$OUT/$f.jsonl" ] || { echo "FAIL: $f.jsonl is empty"; fail=1; }
done

if [ $fail -eq 0 ]; then echo "check: all passed"; else exit 1; fi

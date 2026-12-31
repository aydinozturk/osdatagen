# osdatagen — security-agent SFT from a target's own code

[![Dataset on Hugging Face](https://img.shields.io/badge/%F0%9F%A4%97%20dataset-osdatagen--corpus-yellow)](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![C99](https://img.shields.io/badge/C-99-informational)
![Source backend](https://img.shields.io/badge/source%20backend-Linux%20%7C%20macOS%20%7C%20RTOS-lightgrey)
![Binary backend](https://img.shields.io/badge/binary%20backend%20(REA)-roadmap-orange)

[Türkçe](README.tr.md) · **Dataset:** [huggingface.co/datasets/aydinozturk/osdatagen-corpus](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)

A pipeline that turns a target's own code into **supervised fine-tuning (SFT) data for a
security-audit assistant** — a model that explains a function, struct or enum the way a
reviewer would: where untrusted input enters, how memory is handled, which locking,
reference counting and object lifetimes are involved. You bring a **teacher model**; the
pipeline extracts the target's code, has the teacher explain each piece **grounded in that
code**, and writes chat-format SFT examples. The teacher is instructed to stay with the
evidence and not to invent vulnerabilities; that is an instruction, not a guarantee, so
review samples before you train on them.

## Two extraction backends

**Source — works today.** `osdatagen` is a dependency-free C99 tool that chunks a C/C++
source tree into functions, structs, unions, enums, macros and prototypes (with the
comment above each) and resolves `#if` against the target's real build configuration
(`CONFIG_*`, `IS_ENABLED()`, `__BITS_PER_LONG == 64`, ...). Its first security targets are
the Linux kernel's `net/bluetooth` and `net/`, extracted on an NVIDIA Jetson Nano with that
device's own kernel configuration.

**Binary / REA — roadmap.** When the target ships no source — e.g. **Windows networking**,
where you only have the compiled `.sys` / `.dll` — the same pipeline will reverse-engineer
the binaries with [REA / rea.tools](https://github.com/morluto/rea), a Ghidra-backed RE
toolkit, and feed the recovered pseudocode to the same teacher stage. **Not implemented
yet.**

> **Open source needs no reverse engineering.** For Linux `net/` we read the original `.c`
> sources directly — cleaner and more complete than any decompiler output. REA matters
> only for the *closed* case, where the source is unavailable and the compiled binary is
> all there is.

## Pipeline

1. **Extract** — source (`osdatagen`, today) or binary (REA, roadmap) → records
   `{symbol, kind, code, path}`, with `#if` resolved against the real configuration.
2. **Prompt** — a per-record, security-reviewer prompt.
3. **Teacher** — an OpenAI-compatible teacher model explains each record, grounded in the
   code (`tools/teacher_sft.py`).
4. **Emit** — chat SFT JSONL `{system, user, assistant}`, ready for fine-tuning.

```
   target code ──► extract ──► prompt ──► teacher model ──► SFT JSONL  ──► train a
                   │                                                        security agent
          source : osdatagen            (today)
          binary : REA / Ghidra         (roadmap)
```

## Roadmap

- [ ] REA binary backend (Ghidra) for source-less targets
- [ ] One-shot **Windows `.exe`**: pick a domain (e.g. "Windows network"), hand it a
      teacher model, get SFT out
- [x] Before/after training pairs from real fixes and CVE records (`net/bluetooth`, published)
- [ ] The same for the rest of `net/`, with the scripts in this repository

## Dataset

[huggingface.co/datasets/aydinozturk/osdatagen-corpus](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)
**Published: 2,278 security-review examples built from real `net/bluetooth` fixes**, covering 618
fix commits and 292 CVEs.

| label | what the example asks | train | test |
|---|---|---:|---:|
| `vulnerable` | review the function as it was before the fix | 695 | 93 |
| `fixed` | same question about the function after the fix | 599 | 90 |
| `patch` | write the fix as a unified diff (the answer is the real upstream change) | 705 | 96 |

The test set holds the newest fixes; no function name, commit or CVE is shared with training.

Know this before you use it:

- `vulnerable` means "the code before a fix". Ordinary bugs and security bugs are **not separated**.
- The reviews are written by a teacher model that saw the commit message and the diff. Only a
  handful were compared with the upstream fix; expect some wrong answers.

The dataset card describes the method, the checks and the limitations.

| next | status |
|---|---|
| the same method for the rest of `net/` (core, IPv4/IPv6, netfilter, bridge, sched, ...) | planned |

**Why fixes instead of "explain every function"?** The first attempt had a teacher explain the
functions of `net/bluetooth` one by one, as the stage below does. Most answers called the code correct, including functions with known bugs, so
that output was not published. Starting from a real fix gives the teacher something to be right about.
The scripts that build the fix-based examples are not in this repository yet.

## Teacher stage (`tools/teacher_sft.py`)

```sh
# 1) extract the target's code with the source backend
zcat /proc/config.gz > kernel.config      # -c takes a plain-text config
./osdatagen --allow-any-root --target "Linux net" \
    --target-release "4.9.253 (Jetson L4T R32.6.1)" --target-arch aarch64 \
    -s net=linux-4.9.253 -c kernel.config -o out_net

# 2) have a teacher model explain every function/struct/enum, as a security reviewer
export OPENAI_BASE_URL=https://your-endpoint/v1
export OPENAI_API_KEY=...                 # read from env only; never written to output
export TEACHER_MODEL=your-model
export DOMAIN="the Linux kernel networking stack (net/)"
python3 tools/teacher_sft.py out_net/raw.jsonl net_security_sft.jsonl
```

This stage explains code; it does not find vulnerabilities. Do not read "looks correct" in its
output as a security verdict (see [Dataset](#dataset)).

The run is **resumable**: re-running labels only the records that are still missing. An
answer that hits the token limit is retried with a larger budget and is never written cut
off. The code of every selected record is sent to the endpoint you configure, so use one you
trust with it. Python 3.6+, standard library only.

---

## Source backend: osdatagen

A dependency-free data collector written in C99. It turns the code, configuration and
documentation of **the operating system it runs on** into JSONL. When an RTOS (or any other
OS) cannot run the tool itself, the same binary runs on a development machine in **host
mode** against that system's source tree and build configuration.

The output describes the system as it is actually built: `#if` blocks are evaluated against
the running kernel's configuration (`CONFIG_*`, `IS_ENABLED()`, `__BITS_PER_LONG == 64`,
...), Kconfig help texts are joined with the values the running kernel was built with, and
system calls are listed with the numbers this machine's ABI uses.

### Architecture

```
            +---------------------- portable core (same everywhere) ----------------------+
 source --> | cscan.c   C/C++ chunker: functions, prototypes, struct/union/enum, typedefs,  |
 tree       |           macros + the comment right above them; evaluates #if conditions   |
            |           against the running configuration (CONFIG_*, IS_ENABLED, ==, &&)  |
 Kconfig -> | kconfig.c option + help text  x  value in the running kernel (y/m/n)        |
 man -----> | man.c     rendered to text with the system's own formatter (mandoc / man)   |
            | emit.c    raw / pretrain / chat / prompt formats, dedup, secret filter       |
            +------------------------------------------------------------------------------+
                 ^ identity, default roots, live configuration, syscall table, privacy rules
            +----+---------------+------------------+-------------------+------------------+
            | os_linux.c         | os_darwin.c      | os_windows.c      | os_posix.c       |
            | uname, os-release, | uname, sysctl,   | RtlGetVersion,    | BSD, QNX, NuttX..|
            | /lib/modules/..    | SDK headers,     | Windows SDK/WDK   | (uname + roots   |
            | /proc/config.gz,   | Kernel.framework,| headers           |  given by hand)  |
            | asm-generic unistd | sys/syscall.h    |                   |                  |
            +--------------------+------------------+-------------------+------------------+
            host mode (--target): RTOS / foreign tree, identity and config from flags
```

The backend is chosen at compile time (`__linux__`, `__APPLE__`, `_WIN32`, other POSIX
systems), so the same source compiles everywhere and recognises the system it was built on.

### Build

```sh
make                 # Linux / macOS / BSD
make debug           # AddressSanitizer + UBSan build
make check           # build, then run the synthetic test tree in host mode
# Windows (MSVC):    cl /O2 /Fe:osdatagen.exe src\*.c                                (not yet built or tested)
# Windows (MinGW):   x86_64-w64-mingw32-gcc -O2 -o osdatagen.exe src/*.c -lshell32   (not yet built or tested)
```

### Usage

```sh
./osdatagen                          # describe this system -> osdata_out/
./osdatagen -f chat -o data          # chat format only
./osdatagen -s full=/path/linux-source   # also scan a full kernel source tree
./osdatagen --no-eval                # do not evaluate #if (always take the first branch; for comparison)

# RTOS (host mode): source tree + build configuration
./osdatagen --target Zephyr --target-release 3.7 --target-arch cortex-m4 \
            -s zephyr=~/zephyrproject/zephyr -c build/zephyr/.config -o zephyr_data
./osdatagen --target FreeRTOS --target-release 11.1 --target-arch cortex-m7 \
            -s kernel=~/FreeRTOS-Kernel -c app/FreeRTOSConfig.h -o freertos_data
```

`-c` accepts Kconfig `.config` files (`CONFIG_X=y`) and `#define`-style headers
(`autoconf.h`, `FreeRTOSConfig.h`). For example, FreeRTOS blocks such as
`#if ( configUSE_TIMERS == 1 )` are selected according to the real configuration. Scanning
a kernel subsystem that lives under `/home` needs `--allow-any-root`.

Run `./osdatagen --help` for all options.

### Outputs

| file | content | use |
|---|---|---|
| `raw.jsonl` | every field: source, kind, symbol, path, lines, license, `#if` condition, comment, code | the teacher stage, auditing, custom pipelines |
| `pretrain.jsonl` | `{"text": ..., "meta": ...}` | continued pre-training |
| `chat.jsonl` | `{"messages": [system, user, assistant], "meta": ...}` | instruction tuning (doc-grounded) |
| `prompt.jsonl` | `{"id", "prompt", "meta"}` | input for a teacher-model labelling pass |
| `manifest.json` | system identity, roots, counts, skipped items | provenance |

Answers in `chat.jsonl` are built **only from text that exists on the system**: source
comments, Kconfig help, man pages and the syscall table. Nothing in `chat.jsonl` is
generated by a model. Code without documentation gets no question; it goes to `raw.jsonl` /
`prompt.jsonl`. The **teacher stage** reads `raw.jsonl` and writes its explanations to a
separate file; `meta.hash` links each one to its raw record.

Record kinds:
- **code:** function, prototype, struct, union, enum, class, typedef and macro.
- **kconfig:** option, help text and its value in the running kernel.
- **syscall:** number, entry point and prototype.
- **manpage:** a rendered man page.
- **osinfo:** system identity.

### Privacy and safety

- Reads only the roots it is given plus these identity files:
  `/etc/os-release`, `/etc/nv_tegra_release`, `/etc/lsb-release`, `/proc/device-tree/model`,
  `/proc/config.gz`, `/boot/config-<release>`.
- Home directories, `/etc`, `/var`, `/proc`, `/sys`, `/dev` and, on Windows, `C:\Users` are
  refused as roots; `--allow-any-root` overrides this. Such folders found *inside* a root
  are skipped too.
- The host name (`nodename`) is never recorded.
- Symbolic links and Windows reparse points (junctions) are not followed.
- External programs are run without a shell (`fork` + `execvp`) and only for `mandoc`,
  `man`, `zcat` and, on macOS, `xcrun`.
- Man pages are pre-scanned before they reach the formatter. A page with a `.so` pointing
  outside its root, or with a request that reads files or runs commands (`.sy`, `.pso`,
  `.cf`, `.mso`, ...), is skipped, and the formatter runs inside the man root. This is a
  pre-scan of literal requests, not a sandbox.
- Files are opened with `O_NOFOLLOW` and read only if they are regular files; FIFOs, devices
  and symlinks are never read.
- Records carry only the base name of a `-c` file. In `manifest.json` the home directory is
  shown as `~`.
- Chunks that look like private keys or AWS, GitHub or Slack tokens are dropped.
- The license is kept per record: first the file's SPDX line or header text, otherwise the
  tree-level license. Review the licenses yourself before training on the output.

### Verification status (0.1.0)

| backend | status |
|---|---|
| Linux | Built and run on a Jetson Nano (L4T R32.6.1, gcc 7.5). ASan, UBSan and LSan clean. Two runs produced byte-identical output. Every line is valid JSON. |
| macOS | Run on macOS 27 (clang 21). ASan and UBSan clean. |
| host / RTOS | Run on the FreeRTOS-Kernel tree with `FreeRTOSConfig.h`. |
| POSIX (BSD, QNX ...) | Syntax check only (`-fsyntax-only`); never run. |
| Windows | Never compiled or run. The code was reviewed by reading only. |
| teacher stage | Limit, resume and cut-off handling tested against a local mock endpoint. |
| binary / REA | Not implemented. |

The `#if` evaluator was compared with `gcc -E` on the Jetson (`tools/compare_cpp.py`). The
sample is the alphabetically first 60 `include/linux` headers among the 429 where the two
scan modes differ:

- 1,308 of the 1,314 symbols kept by the evaluator are also present in the preprocessor
  output.
- With the first-branch policy (`--no-eval`) the figure is 1,068 of 1,514.

This measures whether the chosen branch is right; it does not count symbols the scan never
finds.

An independent review found nine defects (among them a man page `.so` that could pull in
files outside the root, undefined behaviour in `#if` arithmetic, a hang on FIFOs and a
quadratic case on crafted input). All are fixed, each with a regression test, and a
2,400-iteration mutation fuzz run (`tools/fuzz.py`) of the fixed build found no problems.
The fixes themselves were verified by the author, not re-reviewed independently.

### Tools

- `tools/teacher_sft.py`: the teacher stage — turns `raw.jsonl` into security SFT with an
  OpenAI-compatible teacher model (resumable, standard library only).
- `test/check.sh` (`make check`): runs host mode on the synthetic tree in `test/tree` and
  checks branch selection, Kconfig values and syscall resolution.
- `tools/fuzz.py`: mutation fuzzer for the ASan/UBSan build (`make debug`).
- `tools/compare_cpp.py`: compares evaluated and first-branch scans of a kernel header tree
  with `gcc -E`.
- `tools/schema_check.py`: checks that every field of a JSONL file has a single type (what
  `datasets`/pyarrow need).

### Limitations

- Parsing is lexical; no compiler is used. `#if` conditions are evaluated with the
  configuration, the predefines and macros from the same file. **Macros defined in other
  headers are unknown.** Example: `NR_CPUS` is derived from `CONFIG_NR_CPUS`. When a
  condition cannot be decided the first branch is taken and the record is marked
  `"pp":"assumed"`.
- Windows ships no OS source; only SDK and WDK headers are used (the binary backend above is
  the planned answer for Windows internals). Windows syscall numbers are undocumented and
  change between builds, so they are not extracted.
- Most RTOSes have no file system or processes; use host mode for them. Systems with a POSIX
  layer (QNX, NuttX, VxWorks RTP) can build the tool on the device with `os_posix.c`.
- The Jetson's `linux-headers` package has no kernel `.c` files. The full source is in
  NVIDIA's L4T source package, or the matching kernel.org tarball, and is added with `-s`.

## Security & intended use

This is **defensive** tooling. It produces training data to help a model audit code and
binaries **you are authorized to analyze** — your own systems, open-source software, or
targets you have permission to test. Teacher answers can be wrong: treat them as training
data to be checked, not as audit findings. Reverse-engineering third-party binaries
may be restricted by licence or law in your jurisdiction; honouring that is the operator's
responsibility.

## Citation

If you use osdatagen or the dataset, please cite it; GitHub's "Cite this repository" button
uses [CITATION.cff](CITATION.cff).

## License

The tool's code is under the [MIT License](LICENSE). The generated data keeps the licenses
of the software it was extracted from; every record carries a `license` field.

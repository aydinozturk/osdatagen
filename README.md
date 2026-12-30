# osdatagen: teach an LLM the operating system it runs on

[![Dataset on Hugging Face](https://img.shields.io/badge/%F0%9F%A4%97%20dataset-osdatagen--corpus-yellow)](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![C99](https://img.shields.io/badge/C-99-informational)
![Platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20macOS%20%7C%20RTOS%20(host%20mode)-lightgrey)

[Türkçe](README.tr.md) · **Dataset:** [huggingface.co/datasets/aydinozturk/osdatagen-corpus](https://huggingface.co/datasets/aydinozturk/osdatagen-corpus) (75k records: Linux on an NVIDIA Jetson Nano, and FreeRTOS)

A dependency-free data collector written in C99. It turns the code, configuration and
documentation of **the operating system it runs on** into JSONL training data that teaches an AI
model about that system. When an RTOS (or any other OS) cannot run the tool itself, the same
binary runs on a development machine in **host mode** against that system's source tree and build
configuration.

The output describes the system as it is actually built: `#if` blocks are evaluated against the
running kernel's configuration (`CONFIG_*`, `IS_ENABLED()`, `__BITS_PER_LONG == 64`, ...), Kconfig
help texts are joined with the values the running kernel was built with, and system calls are
listed with the numbers this machine's ABI uses.

## Architecture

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

The backend is chosen at compile time (`__linux__`, `__APPLE__`, `_WIN32`, other POSIX systems),
so the same source compiles everywhere and recognises the system it was built on.

## Build

```sh
make                 # Linux / macOS / BSD
make debug           # AddressSanitizer + UBSan build
make check           # build, then run the synthetic test tree in host mode
# Windows (MSVC):    cl /O2 /Fe:osdatagen.exe src\*.c                                (not yet built or tested)
# Windows (MinGW):   x86_64-w64-mingw32-gcc -O2 -o osdatagen.exe src/*.c -lshell32   (not yet built or tested)
```

## Usage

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

`-c` accepts Kconfig `.config` files (`CONFIG_X=y`) and `#define`-style headers (`autoconf.h`,
`FreeRTOSConfig.h`). For example, FreeRTOS blocks such as `#if ( configUSE_TIMERS == 1 )` are
selected according to the real configuration.

Run `./osdatagen --help` for all options.

## Outputs

| file | content | use |
|---|---|---|
| `raw.jsonl` | every field: source, kind, symbol, path, lines, license, `#if` condition, comment, code | auditing, custom pipelines |
| `pretrain.jsonl` | `{"text": ..., "meta": ...}` | continued pre-training |
| `chat.jsonl` | `{"messages": [system, user, assistant], "meta": ...}` | instruction tuning |
| `prompt.jsonl` | `{"id", "prompt", "meta"}` | input for a teacher-model labelling pass |
| `manifest.json` | system identity, roots, counts, skipped items | provenance |

Answers in `chat.jsonl` are built **only from text that exists on the system**: source comments,
Kconfig help, man pages and the syscall table. Nothing is generated by a model. Code without
documentation gets no question; it goes to `prompt.jsonl` instead, where a teacher model can
explain it later and the answer can be joined back by `id`.

Record kinds:
- **code:** function, prototype, struct, union, enum, class, typedef and macro.
- **kconfig:** option, help text and its value in the running kernel.
- **syscall:** number, entry point and prototype.
- **manpage:** a rendered man page.
- **osinfo:** system identity.

## Privacy and safety

- Reads only the roots it is given plus these identity files:
  `/etc/os-release`, `/etc/nv_tegra_release`, `/etc/lsb-release`, `/proc/device-tree/model`,
  `/proc/config.gz`, `/boot/config-<release>`.
- Home directories, `/etc`, `/var`, `/proc`, `/sys`, `/dev` and, on Windows, `C:\Users` are refused
  as roots; `--allow-any-root` overrides this. Such folders found *inside* a root are skipped too.
- The host name (`nodename`) is never recorded.
- Symbolic links and Windows reparse points (junctions) are not followed.
- External programs are run without a shell (`fork` + `execvp`) and only for `mandoc`, `man`,
  `zcat` and, on macOS, `xcrun`.
- Man pages are pre-scanned before they reach the formatter. A page with a `.so` pointing outside
  its root, or with a request that reads files or runs commands (`.sy`, `.pso`, `.cf`, `.mso`, ...),
  is skipped, and the formatter runs inside the man root. This is a pre-scan of literal requests,
  not a sandbox.
- Files are opened with `O_NOFOLLOW` and read only if they are regular files; FIFOs, devices and
  symlinks are never read.
- Records carry only the base name of a `-c` file. In `manifest.json` the home directory is shown
  as `~`.
- Chunks that look like private keys or AWS, GitHub or Slack tokens are dropped.
- The license is kept per record: first the file's SPDX line or header text, otherwise the
  tree-level license. Review the licenses yourself before training on the output.

## Verification status (0.1.0)

| backend | status |
|---|---|
| Linux | Built and run on a Jetson Nano (L4T R32.6.1, gcc 7.5). ASan, UBSan and LSan clean. Two runs produced byte-identical output. Every line is valid JSON. |
| macOS | Run on macOS 27 (clang 21). ASan and UBSan clean. |
| host / RTOS | Run on the FreeRTOS-Kernel tree with `FreeRTOSConfig.h`. |
| POSIX (BSD, QNX ...) | Syntax check only (`-fsyntax-only`); never run. |
| Windows | Never compiled or run. The code was reviewed by reading only. |

The `#if` evaluator was compared with `gcc -E` on the Jetson (`tools/compare_cpp.py`). The sample
is the alphabetically first 60 `include/linux` headers among the 429 where the two scan modes
differ:

- 1,308 of the 1,314 symbols kept by the evaluator are also present in the preprocessor output.
- With the first-branch policy (`--no-eval`) the figure is 1,068 of 1,514.

This measures whether the chosen branch is right; it does not count symbols the scan never finds.

An independent review found nine defects (among them a man page `.so` that could pull in files
outside the root, undefined behaviour in `#if` arithmetic, a hang on FIFOs and a quadratic case on
crafted input). All are fixed, each with a regression test, and a 2,400-iteration mutation fuzz
run (`tools/fuzz.py`) of the fixed build found no problems. The fixes themselves were verified by
the author, not re-reviewed independently.

## Tools

- `test/check.sh` (`make check`): runs host mode on the synthetic tree in `test/tree` and checks
  branch selection, Kconfig values and syscall resolution.
- `tools/fuzz.py`: mutation fuzzer for the ASan/UBSan build (`make debug`).
- `tools/compare_cpp.py`: compares evaluated and first-branch scans of a kernel header tree with
  `gcc -E`.
- `tools/schema_check.py`: checks that every field of a JSONL file has a single type (what
  `datasets`/pyarrow need). Python 3.6+, standard library only.

## Limitations

- Parsing is lexical; no compiler is used. `#if` conditions are evaluated with the configuration,
  the predefines and macros from the same file. **Macros defined in other headers are unknown.**
  Example: `NR_CPUS` is derived from `CONFIG_NR_CPUS`. When a condition cannot be decided the first
  branch is taken and the record is marked `"pp":"assumed"`.
- Windows ships no OS source; only SDK and WDK headers are used. Windows syscall numbers are
  undocumented and change between builds, so they are not extracted.
- Most RTOSes have no file system or processes; use host mode for them. Systems with a POSIX layer
  (QNX, NuttX, VxWorks RTP) can build the tool on the device with `os_posix.c`.
- The Jetson's `linux-headers` package has no kernel `.c` files. The full source is in NVIDIA's L4T
  source package and can be added with `-s`.

## Citation

If you use osdatagen or the dataset, please cite it; GitHub's "Cite this repository" button uses [CITATION.cff](CITATION.cff).

## License

The tool's code is under the [MIT License](LICENSE). The generated data keeps the licenses of the
software it was extracted from; every record carries a `license` field.

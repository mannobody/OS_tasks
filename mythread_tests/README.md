# mythread_tests

A standalone test framework for a minimal POSIX-like threading library (`mythread`). It runs each test in a **forked child process** with a configurable timeout, so a crashing or hanging test never takes down the whole suite.

---

## Build & Run

### Reference implementation (pthreads)

```bash
make check-reference
```

### Your custom implementation

Copy your library directory into impl/custom/ (sources, an .a archive or
a mix — see "Connecting your library" below), then:

```bash
make check-custom
```

### Manual build

```bash
# Reference
make IMPL=reference mythread_tests
./mythread_tests

# Custom
make IMPL=custom mythread_tests
./mythread_tests

# Only some tests: arguments are shell-style name patterns
./mythread_tests 'join_*' kernel_ids
```

Clean up with `make clean` (removes the binary and the generated `build/` shim directory).

---

## Project Structure
```
mythread_tests/
├── include/
│ └── mythread.h 		# Public API — the only mythread.h in the project
├── impl/
│ ├── reference/ 		# pthread-backed reference implementation
│ │ ├── mythread.c
│ │ └── mythread_types.h 	# defines mythread_t / mythread_attr_t
│ └── custom/ 			# Your implementation — copy your library here
│  	 			# (any layout, see "Connecting your library")
├── tests/ 				# Individual test suites
│ ├── tests.h 			# Test declarations for main.c
│ ├── test_create.c
│ ├── test_join.c
│ ├── test_detach.c
│ ├── test_exit.c
│ ├── test_lifecycle.c 	# cross-function lifecycle & process semantics
│ ├── test_race.c 		# concurrency & race scenarios
│ ├── test_resource.c 	# leaks, reclamation, fd hygiene
│ ├── test_errors.c 	# bad-input behaviour
│ ├── test_kernel.c 	# kernel-thread semantics (clone flags, TLS, stack)
│ └── test_stress.c
├── framework/
│ ├── runner.c 			# fork + timeout per test, name filter, flags
│ ├── runner.h
│ ├── assert.h 			# Assertion macros
│ └── colors.h 			# ANSI colour helpers
├── main.c 				# Test registry & entry point
└── Makefile
```

---

### Header resolution rules

There is exactly **one** `mythread.h` — the public contract in include/.
It comes first on the include path, so no implementation header can
shadow it. If your implementation needs its own private declarations,
name the file anything else (e.g. `mythread_impl.h`) and include it only
from your own `.c` files.

The *types* `mythread_t` and `mythread_attr_t` are defined by the
implementation, not by the contract: a pthread wrapper (1.6) and a
userspace scheduler (1.7) represent a thread handle differently. Which
definition wins is resolved like **weak symbols**, but for types:

1. `impl/custom/mythread_types.h` — your file, used verbatim;
2. any other header under your impl directory that defines `mythread_t`
   — wired up through an auto-generated redirect in `build/`;
3. no types header at all — the framework fallback
   (`include/mythread_types_default.h`, `unsigned long` handle) is used,
   and the build prints a NOTE about it.

The fallback lets a skeleton implementation compile before any types are
written. It only fits handles that are binary-compatible with
`unsigned long` (a pthread_t, a kernel TID, a TCB index/pointer — the
three typical designs). Anything else requires your own types header.

---

## Connecting your library

Drop your library into `impl/custom/` — copy the **whole directory**, any
internal layout works. The Makefile discovers everything on its own:

```bash
cp -r ~/my-os-thread-lib mythread_tests/impl/custom
make check-custom
```

What is discovered automatically under `impl/custom/`:

| Your files | What the Makefile does with them |
|---|---|
| `*.c` (any depth) | compiled and linked together with the tests |
| `*.a` (any depth) | linked in as static archives (sources optional) |
| directories containing headers | added to the include path |
| `mythread_types.h` | used as the types header, no questions asked |
| any other header defining `mythread_t` | found and wired up via an auto-generated redirect in `build/` — you don't have to rename anything |
| nothing mentioning `mythread_t` | the framework fallback types are used, a NOTE is printed |

Dropping your library never fails the build over types: at worst the
fallback is used with a NOTE. Watch for that NOTE — if your thread
handle is not an `unsigned long`, the fallback will compile but behave
incorrectly, and you need your own types header.

Two tips:

- If several headers define `mythread_t`, the one picked may surprise
  you — simply name your chosen types header `mythread_types.h` and it
  wins over the auto-detection.
- The generated shim lives in `build/` and is regenerated on every
  build, so renaming your headers later needs no `make clean`.

---

## How it works

1. **Fork-per-test runner (framework/runner.c)**
Each test runs in a child process created with fork(), in a process group of its own. The parent waits with a timeout (default 5000 ms, per-test override via timeout_ms), woken by SIGCHLD rather than by polling. If the child doesn't exit in time it is reported as **TIMEOUT**. Either way the whole group is then killed with SIGKILL, so threads or stray clone()d processes a test leaves behind cannot outlive it; interrupting the runner (^C, SIGTERM) kills the running test's group too. Crashes (segfaults, aborts) are reported as **FAIL** with the signal number. Each result line shows the test's wall time (all repetitions together under `MYTHREAD_REPEAT`).
Arguments to `./mythread_tests` select tests by name with `fnmatch` patterns (`'join_*'`, `'kernel_?ids'`); a pattern list that selects nothing is a failure, so a typo cannot look like a green run.
Each entry in main.c also carries `flags`:
   - `TEST_EXITS_PROCESS` — the test ends the whole process itself (`mythread_exit` from main, or `exit()` from any thread — `exit_from_thread` checks that it takes the whole thread group down); only for such tests is exit code 42 a pass, anywhere else it is a failure like any other code.
   - `TEST_SKIP_SANITIZE` / `TEST_SKIP_VALGRIND` — the test measures something the tool distorts (RSS, the task count, process exit with a helper thread alive) or cannot finish under it; in a TSan/ASan build, or when run under valgrind, it is reported as **SKIP** instead of being run. SKIP is counted separately and does not fail the run.

2. **Negative tests and strict mode (tests/test_errors.c and others)**

   `make IMPL=custom check-strict` rebuilds and runs the suite with
   `-DMYTHREAD_STRICT_ERRORS`. The Makefile enables this compile-time flag
   through `STRICT=1`. Strict mode checks how a custom implementation handles
   cases such as a null start routine, a zero or stale handle, joining a
   detached thread, repeated detach, and self-join. These rejection checks
   accept any nonzero return code. A crash or timeout fails the test.

   POSIX leaves some of these cases undefined, including simultaneous
   `pthread_join` calls on the same target. Some strict checks therefore fail
   with the pthread reference. Use the default build to check the reference.
   In that build, checks guarded by the strict flag are compiled out. Tests
   such as `error_join_invalid` and `join_concurrent` can report `PASS` without
   exercising their strict scenarios. [POSIX `pthread_join`](https://www.man7.org/linux/man-pages/man3/pthread_join.3p.html)

   For example, [`join_concurrent`](tests/test_join.c) requires four calls to
   `mythread_join` on the same target to finish. At least one must succeed, and
   every successful call must receive `0x1234` through the output argument.

3. **Kernel-thread semantics (tests/test_kernel.c)**
A 1.6 library builds threads on `clone()`, and most mistakes there do not break create/join at all. These tests check what the clone flags and the thread setup must provide: errno and `_Thread_local` variables per thread (`CLONE_SETTLS`), one pid and distinct tids (`CLONE_THREAD`), shared memory (`CLONE_VM`) and a shared fd table (`CLONE_FILES`), a 16-byte aligned stack, a stack deep enough for a 128 KiB local array, and malloc/stdio working from many threads at once. Each test was checked to fail on an implementation that lacks the property it checks.

---

## Test environment knobs

| Knob | Meaning |
|---|---|
| `MYTHREAD_REPEAT=20 ./mythread_tests` | run every test N times, each in a fresh process — race-hunt mode (nondeterministic failures report which repetition broke) |
| `MYTHREAD_STRESS_LEVEL` | build-time workload for `stress_scale` and `stress_soak` (see [stress levels](#stress-levels)) |
| `make CPPFLAGS=-DMYTHREAD_DEEP_STACK_KIB=512 ...` | stack depth demanded by `kernel_deep_stack`, in KiB (default 128) — lower it if your library documents a smaller thread stack |
| `MYTHREAD_TIMEOUT_SCALE=10 ./mythread_tests` | multiply every test's timeout (fractions work too) — for slow runs: valgrind, sanitizers, a loaded machine |
| `make sanitize` | the whole suite under ThreadSanitizer — proves tests are race-free and surfaces races in the implementation |
| `make sanitize-mem` | the whole suite under ASan + UBSan (use-after-free, leaks) |
| `make valgrind` | the whole suite under Valgrind memcheck, with `--fair-sched=yes`: valgrind runs one thread at a time and its default scheduler lets a spinning thread starve the rest, which hangs the spin-waiting tests |

The tests synchronize exclusively through C11 `__atomic_*` builtins — no volatile-based "synchronization" (it is not synchronization). No POSIX mutexes/condvars either: a userspace scheduler (1.7) must not be tested through blocking syscalls its own implementation may not survive. Sleeps appear only where wall-clock behaviour itself is under test (join blocking, soak budget) — never as a correctness signal.

### Stress levels

| Level | `stress_scale` sequential create/join cycles | `stress_soak` time budget for batches of four threads |
|---|---:|---:|
| 1 (default) | 1,000 | 2 s |
| 2 | 10,000 | 4 s |
| 3 | 100,000 | 8 s |

Rebuild with `make clean && make CPPFLAGS=-DMYTHREAD_STRESS_LEVEL=3` to select
level 3. The `stress_soak` budget controls how long the test repeats its
workload. The runner's timeout is configured separately via
`MYTHREAD_TIMEOUT_SCALE`.

---

## Requirements

- GCC or Clang (C11)
- Linux (the kernel tests check `clone()` semantics; the runner uses fork, process groups, `waitid` and `sigtimedwait`)
- pthread for the reference implementation

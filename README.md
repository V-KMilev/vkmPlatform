# vkmPlatform

The machine a game runs on: a frame pacer; one thread pool; a child process; a claim on a file; where the system keeps the executable and a user's files; the system asking the process to stop; and a two-GPU laptop's discrete GPU asked for. Windows and Linux. The Windows headers are inside it: no public header reaches them but their one door, `windows_api.h`.

## Conventions

- **One pool, one worker fewer than the physical cores** the process may run on, SMT siblings counted once, as the thread that calls `parallelFor` runs a share too. A process that is one batch of work, as a tool's is, sizes it before its first use instead: `startPool(logicalCpuCount() - 1)` has every logical CPU work.
- **No clock of its own but the frame pacer's**, and nothing kept between calls that a call does not need.
- **A call its header rules out is a caller's error,** asserted, saying why. Where asserts do not run it is refused: it changes nothing, answers empty or false, and logs why at Error, in its assert's words.
- **Text is UTF-8**, a path's too. On Windows, where `std::filesystem` and the system's narrow calls read text by the code page, a program runs with the UTF-8 one (`activeCodePage` in its manifest).

`docs/how-it-works.md` says what each piece does, and why.

## Requirements

C++17, GCC 15.2 or Clang 21.1.8, CMake 3.28: the versions CI builds with, from `ci/toolchain.json`; through `g++` or `clang++` (clang-cl is refused), on Linux or on Windows. On Linux it links the thread library; on Windows `winmm`, `shell32`, `ole32`, `uuid` and `synchronization`.

## Use

Add it as a submodule and `add_subdirectory` it after the one target it requires: `vkm_log`, which it logs through. The build stops with the reason when it is missing.

```
git submodule add https://github.com/V-KMilev/vkmPlatform.git modules/vkmPlatform
```

The library is `vkm_platform`, static and position-independent, for linking into a library of the consumer's own. Headers are included by the library's folder: `#include "vkm_platform/<area>/<header>.h"`; everything is in `Vkm::Platform`.

| Option                     | Default | What                                                                              |
|----------------------------|---------|-----------------------------------------------------------------------------------|
| `VKM_PLATFORM_BUILD_TESTS` | `OFF`   | Builds `vkm_platform_tests`: each test a CTest of its own, labeled `vkm_platform` |

Its asserts follow vkmLog's one switch, `VKM_LOG_ASSERTS`, and otherwise the build type.

## What it holds

| Header                    | What                                                                                                                                                                         |
|---------------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| `time/frame_pacer.h`      | `FramePacer`: a loop's frames held to a rate                                                                                                                                 |
| `threading/thread_pool.h` | `parallelFor`, `parallelGrain`, `addTask`, `Batch`, `addBatch`, `waitForBatch`, `runQueued`, `logicalCpuCount`, `startPool`, `workerCount`, `isWorkerThread`, `shutdownPool` |
| `process/child_process.h` | `ChildProcess`: a program run in the background, its errors read as they come, its output kept whole as its answer                                                           |
| `process/file_lock.h`     | `FileLock`: an exclusive claim on a file, refused to a second and let go when its process ends                                                                               |
| `process/this_process.h`  | `executableDir`, `userConfigDir`, `userStateDir`, `userDocumentsDir`, `attachParentConsole`, `listenForStop`, `stopRequested`                                                |
| `process/discrete_gpu.h`  | `VKM_PLATFORM_PREFER_DISCRETE_GPU()`, for an executable's `main.cpp`                                                                                                         |
| `windows_api.h`           | The Windows headers, for the library's sources                                                                                                                               |

Each is under `vkm_platform/`; the library's own headers are under `vkm_platform/detail/`, which no consumer includes.

## Tests

`tests/` holds the library's own suite, built with `VKM_PLATFORM_BUILD_TESTS` on [vkmTest](https://github.com/V-KMilev/vkmTest), whose target `vkm_test` the consumer adds first: each test is `TEST("what works")` in `tests/<topic>.cpp`, a CTest named `vkm_platform: <what works>` and run in a process of its own, so `ctest -L vkm_platform` runs them in the tree of a consumer that calls `enable_testing()`, with `-C <config>` under a multi-config generator. Beside them, CTests of the library as a consumer builds it: its includes and its CMake.

## License

vkmPlatform is source-available under the [vkmEngine License](LICENSE), the engine's own, which holds for each vkm library used alone.

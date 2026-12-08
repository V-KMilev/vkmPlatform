# vkmPlatform

The machine a game runs on: a window and its input - keys and buttons by names of our own, the pointer, typed text, dropped files - with its cursor and window modes; a frame pacer; one thread pool; a loaded dynamic library, loaded through a copy so it can be rebuilt while it runs; a child process; a claim on a file; where the system keeps the executable and a user's files; the system asking the process to stop; a crash's report and a failed start's message; and a two-GPU laptop's discrete GPU asked for. Windows and Linux. GLFW and the Windows headers are inside it: no public header reaches either but the two doors to them, `glfw_api.h` and `windows_api.h`.

## Conventions

- **A `Window` is an open window**, from its construction to its destruction, and one at a time. A program with none, as a server, makes none: the loop it runs, its input state and its frame pacer are its own, window or not.
- **The window and its input are the main thread's**, as GLFW requires: make it, poll it and ask it from the thread that runs the frame.
- **The window reports; its caller decides.** Its close button is a report a poll takes (`closeClicked`), and the window stays open until its caller closes it.
- **Keys by where they sit.** `Key::W` is the key a US layout prints W on, whatever the layout. Typed text comes through `InputState::text()`, layout applied. Each key and button has a name of the library's (`name(Key::LeftShift)` is "Left Shift"), a program's word for it in its files: renaming one is a breaking change.
- **The window names no graphics API.** What a renderer needs of it - hints before it exists, the window once it does, presenting and the swap interval - is a `WindowSurface` the renderer implements and hands to the window as it opens.
- **One pool, one worker fewer than the physical cores** the process may run on, SMT siblings counted once, as the thread that calls `parallelFor` runs a share too. A process that is one batch of work, as a tool's is, sizes it before its first use instead: `startPool(logicalCpuCount() - 1)` has every logical CPU work.
- **No clock of its own but the frame pacer's**, and nothing kept between calls that a call does not need.
- **A call its header rules out is a caller's error,** asserted, saying why. Where asserts do not run it is refused: it changes nothing, answers empty or false, and logs why at Error, in its assert's words; a `Window` refused so throws, as one that cannot open does.
- **Text is UTF-8**, a path's too. On Windows, where `std::filesystem` and the system's narrow calls read text by the code page, a program runs with the UTF-8 one (`activeCodePage` in its manifest).

## A window

```cpp
using namespace Vkm::Platform;

listenForStop();  // first in main
Window     window("Game", WindowMode::Fullscreen, std::make_unique<MySurface>());  // the renderer's WindowSurface
InputState input;
FramePacer pacer;
pacer.setRate(144);  // 0 runs as fast as frames come

for (bool quit = false; !quit && !stopRequested();) {
    window.poll(input);
    quit = window.closeClicked() || input.wasKeyStruck(Key::Escape);
    // ... draw
    window.present();
    pacer.wait();
    input.endFrame();  // what arrived in the frame is kept until here, for every reader
}
shutdownPool();  // before main returns
```

The window opens on the primary monitor in the mode it is made with. Fullscreen takes the monitor in the video mode it shows, so the display changes no mode; `WindowMode::Windowed` makes a window whose frame fills its monitor's work area, maximized. Neither has a size of its own: a window is as large as its monitor. `setMode` changes it on the monitor it is on.

`docs/how-it-works.md` says what each piece does, and why.

## Requirements

C++17, GCC 15.2 or Clang 21.1.8, CMake 3.28: the versions CI builds with, from `ci/toolchain.json`; through `g++` or `clang++` (clang-cl is refused), on Linux or on Windows. On Linux it links the thread library and `dl`; on Windows `winmm`, `shell32`, `ole32`, `uuid`, `dbghelp` and `synchronization`. GLFW's own needs (on Linux the X11 and the Wayland headers, as it builds for both) are GLFW's, and as GLFW is C, the consumer enables C beside C++ at its top, where CMake asks it of a language a linked target uses.

## Use

Add it as a submodule and `add_subdirectory` it after the one target it requires and does not vendor: `vkm_log`, which it logs through. The build stops with the reason when it is missing. GLFW comes with it, in `modules/glfw`.

```
git submodule add https://github.com/V-KMilev/vkmPlatform.git modules/vkmPlatform
```

The library is `vkm_platform`, static and position-independent, for linking into a library of the consumer's own. Headers are included by the library's folder: `#include "vkm_platform/window/window.h"`; everything is in `Vkm::Platform`. It links GLFW privately: a public header names a GLFW type by its declaration alone, and only code that links `glfw` itself includes `vkm_platform/glfw_api.h`, the one way to GLFW's header. GLFW is static unless the consumer sets `GLFW_LIBRARY_TYPE` to `SHARED` first, which it must when something else of its own links GLFW too.

| Option                     | Default | What                                                                              |
|----------------------------|---------|-----------------------------------------------------------------------------------|
| `VKM_PLATFORM_BUILD_TESTS` | `OFF`   | Builds `vkm_platform_tests`: each test a CTest of its own, labeled `vkm_platform` |

Its asserts follow vkmLog's one switch, `VKM_LOG_ASSERTS`, and otherwise the build type.

## What it holds

| Header                      | What                                                                                                                                                                         |
|-----------------------------|------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| `window/window.h`           | `Window`, `WindowMode`, `CursorMode`                                                                                                                                         |
| `window/window_surface.h`   | `WindowSurface`: what a renderer asks of the window                                                                                                                          |
| `input/key.h`               | `Key`, `MouseButton`, their names, and the one list each is made from                                                                                                        |
| `input/input_state.h`       | `InputState`: one frame of keys, buttons, pointer, scroll, text and dropped files                                                                                            |
| `time/frame_pacer.h`        | `FramePacer`: a loop's frames held to a rate                                                                                                                                 |
| `threading/thread_pool.h`   | `parallelFor`, `parallelGrain`, `addTask`, `Batch`, `addBatch`, `waitForBatch`, `runQueued`, `logicalCpuCount`, `startPool`, `workerCount`, `isWorkerThread`, `shutdownPool` |
| `process/dynamic_library.h` | `DynamicLibrary`: load, load through a copy, symbols                                                                                                                         |
| `process/child_process.h`   | `ChildProcess`: a program run in the background, its errors read as they come, its output kept whole as its answer                                                           |
| `process/file_lock.h`       | `FileLock`: an exclusive claim on a file, refused to a second and let go when its process ends                                                                               |
| `process/this_process.h`    | `executableDir`, `userConfigDir`, `userStateDir`, `userDocumentsDir`, `attachParentConsole`, `listenForStop`, `stopRequested`                                                |
| `process/failure.h`         | `reportCrashes`, `showFailure`: a crash's report and a failed start's message                                                                                                |
| `process/discrete_gpu.h`    | `VKM_PLATFORM_PREFER_DISCRETE_GPU()`, for an executable's `main.cpp`                                                                                                         |
| `glfw_api.h`                | GLFW's header, for code that links `glfw` itself                                                                                                                             |
| `windows_api.h`             | The Windows headers, for the library's sources and `glfw_api.h`                                                                                                              |

Each is under `vkm_platform/`; the library's own headers are under `vkm_platform/detail/`, which no consumer includes.

## Tests

`tests/` holds the library's own suite, built with `VKM_PLATFORM_BUILD_TESTS` on [vkmTest](https://github.com/V-KMilev/vkmTest), whose target `vkm_test` the consumer adds first: each test is `TEST("what works")` in `tests/<topic>.cpp`, a CTest named `vkm_platform: <what works>` and run in a process of its own, so `ctest -L vkm_platform` runs them in the tree of a consumer that calls `enable_testing()`, with `-C <config>` under a multi-config generator. Beside them, CTests of the library as a consumer builds it: its includes and its CMake. A window is made on GLFW's null platform, which needs no display: its surface, its one monitor, its modes and the callbacks it gives GLFW are tested there, and what only a desktop has (input arriving in a poll, the close button pressed, cursor modes shown, the icon shown, a second monitor, the video mode a fullscreen window takes, how the desktop maximizes and restores a window) is walked by hand. A crash is made in a child process, and its report read back.

## License

vkmPlatform is source-available under the [vkmEngine License](LICENSE), the engine's own, which holds for each vkm library used alone. [CONTRIBUTING.md](CONTRIBUTING.md) says how a change is shared.

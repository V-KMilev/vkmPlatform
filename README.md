# vkmPlatform

vkmPlatform is the layer between a game and the operating system. It opens the window, collects the input, holds the frame rate, spreads work over the processor's cores, and deals with programs, files and crashes. The same calls work on Windows and Linux.

It has five parts, and each is a folder under `vkm_platform/`:

| Part                               | What it gives a program                                                                                 |
|------------------------------------|---------------------------------------------------------------------------------------------------------|
| [`window/`](#the-window)           | The window, its cursor, and its mode: fullscreen, borderless or windowed                                |
| [`input/`](#input)                 | One frame of keys, buttons, pointer, wheel, typed text and dropped files                                |
| [`time/`](#the-frame-pacer)        | A loop's frames held to a rate                                                                          |
| [`threading/`](#the-thread-pool)   | One thread pool: loops split over the cores, and background tasks                                       |
| [`process/`](#processes-and-files) | Child programs, dynamic libraries, claims on files, the user's folders, stop requests and crash reports |

The program's own loop ties them together. Each frame, the window copies what the user did into an `InputState`, the game reads it and draws, the window shows the frame, and the pacer waits until the next one is due:

```
the user --> Window::poll --> InputState --> the game --> Window::present --> FramePacer::wait --> the next frame
                                                |
                                                +--> parallelFor and addTask: the thread pool
```

The library uses GLFW inside. A program sees neither GLFW nor the Windows headers, except in its `WindowSurface`, which calls GLFW.

## A first program

```cpp
using namespace Vkm::Platform;

listenForStop();  // first in main
Window     window("Game", WindowMode::Fullscreen, std::make_unique<OpenGLSurface>());  // the renderer's, below
InputState input;
FramePacer pacer;
pacer.setRate(144);  // 0 runs as fast as frames come

for (bool quit = false; !quit && !stopRequested();) {
    window.poll(input);
    quit = window.closeClicked() || input.wasKeyStruck(Key::Escape);
    // ... draw
    window.present();
    pacer.wait();
    input.endFrame();  // what arrived in the frame is kept until here
}
shutdownPool();  // before main returns
```

The window draws through a `WindowSurface`, which a program writes for its renderer. It calls GLFW, so the program links `glfw` too. This is the smallest one for OpenGL, which it loads with [glad](https://github.com/Dav1dde/glad):

```cpp
#include <stdexcept>
#include <string>

#include <glad/gl.h>

#include "vkm_platform/glfw_api.h"  // the way to GLFW's header
#include "vkm_platform/window/window_surface.h"

class OpenGLSurface final : public Vkm::Platform::WindowSurface {
    public:
        std::string hint() const override {
            glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 5);
            glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
            return "OpenGL 4.5 core";
        }

        void attach(GLFWwindow* window) override {
            glfwMakeContextCurrent(window);
            if (gladLoadGL(glfwGetProcAddress) == 0) throw std::runtime_error("OpenGL cannot be loaded");
            glfwSwapInterval(0);
        }

        void present(GLFWwindow* window) override { glfwSwapBuffers(window); }

        void setVSync(GLFWwindow*, bool enabled) override { glfwSwapInterval(enabled ? 1 : 0); }
};
```

## The parts

The headers document every call, and [how it works](docs/how-it-works.md) explains what happens behind them.

### The window

A `Window` is open for as long as the object lives, and only one can be open at a time. GLFW requires that the window is made, polled and asked on the main thread.

- **It opens on the primary monitor and has no size of its own.** `WindowMode::Fullscreen` and `WindowMode::Borderless` fill the monitor without a frame, in the video mode it already shows, and take another one when that monitor is disconnected. A fullscreen window lies over all others on Windows, and is minimized when the user goes to another one. A borderless window stays there, and the other can lie over it. `WindowMode::Windowed` fills the monitor's work area, maximized. `setMode` switches between them on the monitor the window is on. A tool that wants a smaller window calls GLFW's `glfwRestoreWindow` and `glfwSetWindowSize` with `glfwWindow()`.
- **The close button is only a report.** `closeClicked()` says that it was pressed, and the program decides what to do.
- **The window names no graphics API.** A renderer implements `WindowSurface`, which gives the window its hints, takes the window once it exists, presents each frame and sets the swap interval. The program hands the surface to the window it opens.

More: [the window](docs/how-it-works.md#the-window).

### Input

`InputState` is one frame of input. `Window::poll` fills it, and a program without a window, or a test, can fill it through the same calls. What arrives in a frame stays until the loop calls `endFrame()`, so every reader sees it.

- **A key is named by where it sits.** `Key::W` is the key on which a US layout prints W, whatever layout the user has. Typed text is separate: `InputState::text()` has the layout applied.
- **Every key and button has a name,** such as "Left Shift" for `Key::LeftShift`. Programs show these names and write them into their files, so renaming one is a breaking change.

More: [keys and buttons](docs/how-it-works.md#keys-and-buttons), [the device state](docs/how-it-works.md#the-device-state).

### The frame pacer

`FramePacer` holds a loop to a frame rate by sleeping until each frame is due. It belongs to the loop, with or without a window. `sleepUntil` offers the same precise sleep for a time of your own.

More: [the frame pacer](docs/how-it-works.md#the-frame-pacer).

### The thread pool

The process has one pool, made on first use.

- **`parallelFor`** runs a loop on the calling thread, shares it with the pool once that is worth it, and returns when all of it has run. For items you know to be heavy, give it a grain: how many of them make a piece.
- **A `Batch`** does the same in two steps: `addBatch` queues the indices, and `waitForBatch` helps run them and waits for the rest. If nobody has waited for a batch, it waits as it is destroyed, so declare it after all that its work uses.
- **`addTask`** runs something in the background, and nobody waits for it.

By default the pool has one worker fewer than the physical cores the process may run on, because the thread that calls `parallelFor` does a share too. It always has at least one. `startPool` gives it another number, before the first use: `startPool(logicalCpuCount() - 1)` puts every CPU to work. `startPool(0)` makes it without workers: every loop runs on its caller, in order, and the tasks on a thread of their own. A run on workers can be compared with that one.

More: [threads](docs/how-it-works.md#threads).

### Processes and files

- **`ChildProcess`** runs a program in the background. Its errors can be read while it runs, and its output is kept whole as its answer. `stop` asks it to end, and after a grace that you choose ends what is left, with everything it started. One that is started with `converse` can also be written to, and its answers read while it runs.
- **`TerminalProcess`** runs a program in a terminal of its own, which your program shows and types into. It carries the bytes both ways and gives the terminal its size, and what the bytes mean is for you to draw. No call that a frame needs waits. Closing the terminal ends the program, but not a browser that it opened.
- **`DynamicLibrary`** loads a library and finds its symbols. It can load a copy, so that the original can be rebuilt while the program runs.
- **`FileLock`** claims a file. A second claim is refused, or with `wait` waits until the first is gone, and `heldElsewhere()` tells a claim that was refused from one that failed. The claim ends with the process, even in a crash.
- **`LocalConnection`** carries lines of text between two programs on this computer, both ways, and neither sending nor receiving waits. A `LocalListener` waits for programs to call. It takes only those that say its word, and no other computer reaches it.
- **`flushToDisk`** waits until the disk holds what was written to a file.
- **`replaceFile`** renames a file over another in one step. On Windows it waits, for as long as you choose, while another program has one of them open.
- **`removeFile`** deletes a file, and frees its name at once, even while the file is being flushed.
- **This process:** `executableDir`, `userConfigDir`, `userStateDir` and `userDocumentsDir` give the folders a program needs. `listenForStop` and `stopRequested` let it leave its loop when the system asks it to stop. `attachParentConsole` lets a Windows GUI program print to the console it was started from.
- **Failures:** after `reportCrashes`, a crash leaves a report of what crashed, where, and its stack. `showFailure` tells the person at the screen why a program could not start.
- **`VKM_PLATFORM_PREFER_DISCRETE_GPU()`** asks a Windows laptop with two GPUs for the discrete one. On Linux it does nothing.

More: [processes](docs/how-it-works.md#processes).

## Rules that hold everywhere

- **A call that a header rules out is the caller's error.** It is asserted, with the reason. Where asserts are off, the call is refused instead: it changes nothing, returns false or nothing, and logs the same reason at Error. A `Window` that is refused throws, like one that cannot open. Nothing notices a window or an input used off the main thread, nor a `ChildProcess` or a `TerminalProcess` used from two threads at once.
- **Text is UTF-8,** and so are paths. On Windows, `std::filesystem` and the system's narrow calls read text by the code page, so a program there must run with the UTF-8 one (`activeCodePage` in its manifest).

## Adding it to a project

Add the repository as a submodule, together with its own submodule, GLFW:

```
git submodule add https://github.com/V-KMilev/vkmPlatform.git modules/vkmPlatform
git submodule update --init --recursive modules/vkmPlatform
```

Then `add_subdirectory` it, after the one target it needs and does not bring: `vkm_log` of [vkmLog](https://github.com/V-KMilev/vkmLog), which it logs through. The build stops and says so when that target is missing. Link `vkm_platform`, a static library that can also be linked into a shared library of your own. Include headers by the library's folder, and find everything in `Vkm::Platform`:

```cpp
#include "vkm_platform/window/window.h"
```

**Requirements:** C++17 and CMake 3.28, with GCC 15.2 or Clang 21.1.8, the versions that CI builds with (`ci/toolchain.json`). The compiler must run as `g++` or `clang++`; clang-cl is refused. GLFW is C, so the project enables C as well as C++ at its top. On Linux, GLFW needs the X11 and the Wayland headers, because it builds for both, and a `ChildProcess` or a `TerminalProcess` starts only on Linux 5.3 or later. On Windows, a `TerminalProcess` starts only on Windows 10 1809 or later. The library links the system libraries it needs by itself.

| Option                     | Default | What                                                                                                     |
|----------------------------|---------|----------------------------------------------------------------------------------------------------------|
| `VKM_PLATFORM_PROFILER`    | `OFF`   | Shows the pool's pieces, tasks and joins as Tracy zones. Needs your project's target `TracyClient` first |
| `VKM_PLATFORM_BUILD_TESTS` | `OFF`   | Builds `vkm_platform_tests`: each test a CTest of its own, labeled `vkm_platform`                        |

Asserts follow vkmLog's switch, `VKM_LOG_ASSERTS`, or the build type when that is not set.

**Using GLFW yourself,** as a `WindowSurface` does: the library links GLFW privately, so you get no include path to it. Link `glfw` and include `vkm_platform/glfw_api.h`, which is the only way to GLFW's headers. GLFW is static unless you set `GLFW_LIBRARY_TYPE` to `SHARED` first. Do that when something else in your program links GLFW too.

## Headers

Each header is under `vkm_platform/`. The library's own headers are under `vkm_platform/detail/`, and no program includes them.

| Header                       | What                                                                                                                                                        |
|------------------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------|
| `window/window.h`            | `Window`, `WindowMode`, `CursorMode`                                                                                                                        |
| `window/window_surface.h`    | `WindowSurface`                                                                                                                                             |
| `input/key.h`                | `Key`, `MouseButton`, their names, and the list that each is made from                                                                                      |
| `input/input_state.h`        | `InputState`                                                                                                                                                |
| `time/frame_pacer.h`         | `FramePacer`                                                                                                                                                |
| `threading/thread_pool.h`    | `parallelFor`, `addTask`, `Batch`, `addBatch`, `waitForBatch`, `runQueued`, `logicalCpuCount`, `startPool`, `workerCount`, `isWorkerThread`, `shutdownPool` |
| `process/dynamic_library.h`  | `DynamicLibrary`                                                                                                                                            |
| `process/child_process.h`    | `ChildProcess`                                                                                                                                              |
| `process/file_lock.h`        | `FileLock`                                                                                                                                                  |
| `process/local_connection.h` | `LocalConnection`, `LocalListener`                                                                                                                          |
| `process/terminal_process.h` | `TerminalProcess`, `TerminalSize`                                                                                                                           |
| `process/file_flush.h`       | `flushToDisk`                                                                                                                                               |
| `process/file_replace.h`     | `replaceFile`                                                                                                                                               |
| `process/file_remove.h`      | `removeFile`                                                                                                                                                |
| `process/this_process.h`     | `executableDir`, `userConfigDir`, `userStateDir`, `userDocumentsDir`, `attachParentConsole`, `listenForStop`, `stopRequested`                               |
| `process/failure.h`          | `reportCrashes`, `showFailure`                                                                                                                              |
| `process/discrete_gpu.h`     | `VKM_PLATFORM_PREFER_DISCRETE_GPU()`                                                                                                                        |
| `glfw_api.h`                 | GLFW's headers, for code that links `glfw` itself                                                                                                           |
| `windows_api.h`              | The Windows headers, for the library's sources and `glfw_api.h`                                                                                             |

## Tests

`VKM_PLATFORM_BUILD_TESTS` builds the library's suite, in `tests/`. It uses [vkmTest](https://github.com/V-KMilev/vkmTest), so add its target `vkm_test` before the library. Each test is a `TEST("what works")` in `tests/<topic>.cpp`. It becomes a CTest named `vkm_platform: <what works>` and runs in a process of its own. In a project that calls `enable_testing()`, run them with `ctest -L vkm_platform`, and add `-C <config>` under a multi-config generator. Beside them, CTests check the library as a consumer builds it: its includes and its CMake.

The window is tested on GLFW's null platform, which needs no display. That covers its surface, its one monitor, its modes and its callbacks. `x11/window.cpp` also opens one on X11, on a virtual server (Xvfb) that it starts itself, and is skipped where Xvfb is not installed. On Windows, one test shows a fullscreen window on the desktop for a moment. What only a real desktop has is checked by hand: input arriving in a poll, the close button, how cursor modes and the icon look, the mouse's own movement, a second monitor, one that is disconnected, the video mode of a fullscreen window, how it lies beside other windows while they have the focus, and how the desktop maximizes and restores a window. Crashes are made in a child process, and the test reads the report they leave.

## License

vkmPlatform is source-available under the [vkmEngine License](LICENSE), the engine's own, which holds for each vkm library used alone. [CONTRIBUTING.md](CONTRIBUTING.md) says how a change is shared.

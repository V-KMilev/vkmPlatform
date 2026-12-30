# Changelog

Notable changes to vkmPlatform, newest first. Each release is tagged `vX.Y.Z`.

## 1.1.0

A program can make sure that what it saved outlasts a power cut, a window can be borderless, and a program can talk with others: with one that it starts, with one in a terminal of its own, and with one that already runs on the same computer.

- **A save that has reached the disk.** `flushToDisk` waits until the disk holds what was written to a file. Until then the system may have it in memory alone, for half a minute or so, and a power cut takes it. The wait can be long, so call it from a thread that can wait.
- **A file replaced in one step.** `replaceFile` renames a file over another, so whoever opens it finds the whole old one or the whole new one. On Windows it waits, for as long as you choose, while another program has one of them open. A folder in the way is refused at once, and on Windows a read-only file too. Linux replaces a read-only file.
- **Who holds a claim.** `FileLock::heldElsewhere` is true when a claim was refused because someone else holds the file, and false when it failed for another reason, as on a disk that takes no locks.
- **A borderless window.** `WindowMode::Borderless` fills the monitor as `Fullscreen` does, but stays there when the user goes to another window, and that window can lie over it. A `Fullscreen` one is minimized then, as before.
- **It fits its monitor again.** A window that fills its monitor takes the monitor's new size when the user comes back to it, also on Windows.
- **The size in the log.** The log names the window's size once the desktop has settled it, as `Size -> 1920x1080`. The lines "Opened the window" and "Mode ->" no longer name one.
- **What a library needs may lie beside it.** `DynamicLibrary::load` finds it there on Windows too. It no longer looks in `PATH` or in the working folder, because a library that is found there on one computer is missing on the next. On Windows a name without a folder is a file in the working folder and nothing else, so give a system's library its whole path. The log names a library that is needed and not there.
- **A file that is deleted is gone at once.** `removeFile` frees the name also while `flushToDisk` still has the file open, which the standard function may not do on Windows.
- **GLFW's Windows handle.** `glfw_api.h` brings `glfwGetWin32Window` on Windows.
- **Talk with a program that you started.** `ChildProcess::converse` starts a program whose input `write` fills, and `takeAnswer` gives what it answered so far. `start` is as before.
- **A terminal of its own.** `TerminalProcess` runs a program that works only where a person sits before it. You read what it draws, type into it and give the terminal its size. It takes Linux 5.3, or Windows 10 1809, or later.
- **Two programs on one computer.** A `LocalListener` waits for programs that know its word, and gives a `LocalConnection` for each, which carries lines of text both ways. No other computer reaches it.
- **Arguments on Windows.** An argument that ends in a backslash reaches the program that a batch file hands it to whole. The batch file itself sees that backslash doubled.
- **A clean start on Linux.** A program that `ChildProcess` starts ignores no signal, also where yours ignores some.

If your code names every `WindowMode` in a `switch`, give it a case for `Borderless`. If it saves the mode as a number, `Windowed` is 2 now and was 1.

## 1.0.0

The first release: the layer between a game and the operating system, with the same calls on Windows and Linux. `vkm_platform` is a static library that uses your project's `vkm_log`. GLFW comes with it, and only your `WindowSurface` calls it: the rest of a program sees neither GLFW's header nor the Windows headers. The [README](README.md) has a first program with the smallest such surface for OpenGL, and [how it works](docs/how-it-works.md) explains the reasons behind each part.

- **The window.** A `Window` is open for as long as the object lives, fullscreen or maximized, with four cursor modes. It names no graphics API: your renderer implements `WindowSurface`, which the window draws through. The close button is only a report (`closeClicked()`), so your program decides what it does. While its cursor is disabled, the pointer moves as the mouse does, without the desktop's speed and acceleration. A fullscreen window whose monitor is disconnected takes another. `isMinimized()` says when the display may not pace your loop.
- **Input.** An `InputState` holds one frame of keys, mouse buttons, pointer movement, scrolling, typed text and dropped files. A key is named by where it sits on the keyboard, whatever layout the user has, and every key and button has a name that a program can show and save.
- **The frame rate.** `FramePacer` holds a loop to a rate. Its `sleepUntil` gives a loop the same precise sleep for a time of its own, and never returns early.
- **Threads.** One thread pool for the whole process, which by default leaves one physical core to the thread that uses it; `startPool` gives it another number of workers. `parallelFor` measures a loop as it starts, and the pool measures what a hand-off to its workers costs as the program runs, so a loop is shared once that is worth it on this machine at this load; `addTask` runs something in the background, and a `Batch` is queued now and waited for later, at the latest as it is destroyed. Queuing work never waits for another thread.
- **Loops without threads.** `startPool(0)` makes the pool without workers: every loop and batch runs on its caller, in order, so that a run on workers can be compared with it. A thread of its own still runs the tasks.
- **The pool in a profile.** The CMake option `VKM_PLATFORM_PROFILER` shows the pool's pieces, tasks and joins as Tracy zones, through your project's `TracyClient`. It is off by default.
- **Programs.** `ChildProcess` runs a program in the background. Its errors can be read while it runs, and its output is handed over whole once it has ended. Stopping it asks first, and after a grace that you choose ends what is left, with everything the program started.
- **Libraries.** `DynamicLibrary` loads a library and finds its symbols. `loadCopy` loads a copy, so that the library can be rebuilt while your program uses it.
- **Files and folders.** A `FileLock` claims a file for one holder at a time, and the claim ends with the process, even in a crash. `executableDir`, `userConfigDir`, `userStateDir` and `userDocumentsDir` give the folders that a program needs.
- **A claim that waits.** `FileLock::wait` claims a file like the constructor, but while another holds it, waits until they let go, and says so once in the log.
- **Stopping.** After `listenForStop`, `stopRequested` says that the system asked the process to end, as a terminal that closes does too, so that a loop can finish its frame and leave.
- **Crashes.** After `reportCrashes`, a crash writes a report of what crashed, where, and the top 64 frames of its stack, and the log's last lines are written before it. On Windows a minidump goes with it. A stack overflow on the thread that called `reportCrashes` or on a worker of the pool is reported on 64 KiB of stack kept for it. `showFailure` tells the person at the screen why the program stops.
- **On Windows only.** `attachParentConsole` lets a windowed program print to the console that started it, and `VKM_PLATFORM_PREFER_DISCRETE_GPU()` asks a laptop with two GPUs for the faster one. With GCC, a thread's `thread_local` objects are destroyed before their memory is freed. The compiler's runtime does it the other way around, which ends a program now and then.

What your code must do:

- **Open and use the window on the main thread,** and open only one at a time.
- **Call `shutdownPool()` before `main` returns,** and `listenForStop()` first in `main`.
- **Give `parallelFor` a grain when you know your items to be heavy,** such as a row of an image each. Without one it runs the first items on the calling thread to find out.
- **Make no call that a header rules out.** Such a call is asserted, with the reason. Where asserts are off, it is refused and logged as an error.
- **Fetch the submodule** GLFW along with the library.
- **Build with GCC 15.2 or Clang 21.1.8,** C++17 and CMake 3.28. Your project needs C as well as C++, because GLFW is written in C. On Linux, GLFW needs the X11 and the Wayland headers, and a `ChildProcess` starts only on Linux 5.3 or later.

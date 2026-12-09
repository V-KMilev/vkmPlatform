# Changelog

Notable changes to vkmPlatform, newest first. Each release is tagged `vX.Y.Z`.

## 1.0.0

The first release: the machine a game runs on, for Windows and Linux. `vkm_platform` is a static library on GLFW, which comes with it, and on the consumer's `vkm_log`; no public header reaches GLFW or the Windows headers but the two doors to them, `glfw_api.h` and `windows_api.h`.

- **`Window`**: an open window, one at a time and the main thread's, with its cursor and window modes. Its close button is a report its caller acts on, and a renderer hands it a `WindowSurface`, so the window names no graphics API.
- **`InputState`**: one frame of keys and buttons by where they sit, each with a name of the library's, the pointer, scroll, typed text and dropped files.
- **`FramePacer`**: a loop's frames held to a rate.
- **One thread pool**: `parallelFor`, tasks and batches, on one worker fewer than the physical cores, its hand-off taking no lock.
- **`DynamicLibrary`**: a library loaded in place, or through a copy so it can be rebuilt while it runs.
- **`ChildProcess`**: a program run in the background, its errors read as they come and its output kept whole as its answer; a stop is asked before it is forced.
- **`FileLock`**: an exclusive claim on a file, refused to a second and let go when its process ends.
- **This process**: where the system keeps the executable and a user's files, the system asking the process to stop, a parent's console on Windows, and a two-GPU laptop's discrete GPU asked for.
- **A crash's report**: `reportCrashes` leaves a report of what crashed, where, and its stack, with the log's last lines written first; `showFailure` tells the person running the program why it stops, where they will see it.
- **A call its header rules out** is asserted, saying why; where asserts do not run it is refused and logged.

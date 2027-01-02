# How vkmPlatform works

This page explains what each part of the library does behind its headers, and why it does it that way. The [README](../README.md) says what the parts are for, and the headers say how to call them. Read a section here before you change that part, or when its behavior surprises you.

## The window

A `Window` is one GLFW window. It is open from its constructor to its destructor, and it owns the renderer's `WindowSurface` for that time.

**Why only one.** GLFW belongs to the whole process. The window sets GLFW up when it opens and ends it when it closes. A second window would share that GLFW and lose it when the first one closed, so a second window is refused. When a window fails to open, the surface lets the window go first, and GLFW is ended before the throw leaves the constructor.

**Setting the same thing again costs nothing.** If the window already has a mode, a vsync setting or a cursor mode, asking for it again calls neither GLFW nor the surface. A loop can therefore work these out and set them every frame.

**A window that fills its monitor,** fullscreen or borderless, is created on that monitor. Creating it hidden and then giving it the monitor would fail: on Wayland it would never be shown, and on Windows it would be shown without the focus. It asks for the monitor's current refresh rate as well as its size, because otherwise GLFW takes the fastest mode of that size and the display changes mode.

**A borderless window stays when the user leaves it.** That is all in which it differs from a fullscreen one, which GLFW minimizes as another window takes the focus, and lays over all other windows on Windows. For a borderless window the library turns the first off (`GLFW_AUTO_ICONIFY`) and takes the second back, so the window that has the focus can lie over it. A window that goes from borderless to fullscreen keeps its monitor, and GLFW then leaves its place among the others as it was. So the library sets both each time a window takes a mode that fills the monitor.

**It fits its monitor again when the user comes back.** The desktop may change its resolution while the user is away. X11 and Wayland then fit the window to its monitor by themselves, and Windows does not. So the first poll after the focus comes back fits it again. While a window fills its monitor, GLFW keeps the display from going to sleep, also when the user has left it.

**A window whose monitor is disconnected takes another.** GLFW takes it off the monitor and leaves it a framed window in the desktop's corner. The next poll puts it on the monitor it then overlaps most. While no monitor is left, every poll tries again. A minimized window waits until it is restored, because GLFW shows a window that it puts on a monitor.

**A windowed window** is made hidden, placed, and then shown, so it never appears anywhere else first. It is sized so that its frame fills the monitor's work area, and then it is maximized. The size is the one it returns to when it is restored. It also matters on Windows, which keeps a window maximized if it was maximized before it filled the monitor, so maximizing it again changes nothing. Once it is maximized, the desktop fits the frame to the screen, however it draws the frame. On X11 GLFW asks the window manager for the frame of a hidden window, and it can wait forever for the answer. So a window that opens there leaves the frame out: its content alone is as large as the work area. One rule places the window for the constructor, for `setMode` and after a lost monitor.

GLFW keeps each hint for every window made later, and ImGui's detached panels are such windows. The window therefore puts back the two hints it sets for itself, which hide it and choose its refresh rate, as soon as it is made.

**What GLFW refuses is logged as a warning.** GLFW logs nothing itself, so the window gives it a callback. The warning comes before the library's own line or throw about the same failure. Each refusal is logged once for each window, and so is a mode change that the monitor cannot give. A caller that asks again every frame would otherwise fill the log, as ImGui does when it asks for a window's position on Wayland.

**Input arrives in callbacks, inside `poll()` or `pump()`,** on the main thread. The window holds the caller's `InputState` only while such a call runs.

- A key or button can change outside a call. Every key is released when the window loses the focus, for example, and on Windows that can happen when the program shows another window. These changes are kept for the next call, so no key stays down.
- Typed text, the wheel and dropped files outside a call belong to no frame, so they are dropped.
- The pointer's position is kept by callback and handed over once per poll, so its step is the movement of the whole frame. A pump hands it over without a step (`warpTo`), because movement during a long startup belongs to no frame.
- GLFW reports no position when the pointer leaves the window, and its last report is still inside. The window asks for the position at that moment.
- Entering and leaving `CursorMode::Disabled` moves the cursor, although the user did not move it. The next poll takes the new position without a step.
- While the cursor is `Disabled`, the pointer moves by the mouse's own steps (GLFW's raw mouse motion), without the desktop's speed and acceleration. A view that the mouse turns then turns as far for the same movement of the hand, however fast it was made. Where the system gives no such steps, as X11 without XInput2, the pointer moves as the desktop moves it.

**The close button** only leaves a report. Its callback sets a mark, and the next poll takes it (`closeClicked`). Nothing closes by itself: the caller ends its loop, or asks the user first.

**Sizes and the refresh rate are kept, not asked for.** On X11 every question is a round trip to the server, so callbacks keep the window's and the framebuffer's sizes, whether it is minimized and whether it has the focus. The desktop may give a window another size than it asked for, and says so only in a later poll. So the log names the size once a poll has left it as it was, and again after each change. The refresh rate is read when the window is made, moved, changes mode or, fullscreen, has the focus back. A fullscreen window is on the monitor GLFW names. A windowed one is on the monitor it overlaps most. Wayland does not tell a window where it is, and GLFW warns about that, so there a windowed window counts as being on the monitor at the desktop's origin.

## Keys and buttons

Every key is one row of `VKM_PLATFORM_KEYS` in `input/key.h`, and every button is one row of `VKM_PLATFORM_BUTTONS`. A row holds the key, its name and the suffix of its GLFW code. The enum, the names (`input/key.cpp`) and the codes (`detail/glfw_codes.cpp`) are all expanded from that list, so they cannot disagree.

The rows are in the order of GLFW's codes, up to GLFW's last code. A compile-time check holds both. The order lets a code be found by bisection, and a walk over the keys meets them in the order of the codes. The check on the last code means that a GLFW that adds a key after it fails to compile until the key has a row. The window drops the event of a code that no key has, such as `GLFW_KEY_UNKNOWN`.

## The device state

`InputState` uses the library's own names and contains no GLFW. That is what lets a program without a window, or a test, fill it.

One poll can contain both a press and its release. The state of the key alone would miss that, so `InputState` records three more things about a key:

- A **strike**: the key went down this frame.
- A **restrike**: the key was down when the last frame ended, and was let go and struck again since.
- **Typed**: the key went down or repeated. A repeat is a press of a key that is already held.

Everything that arrives in a frame is kept until the loop ends the frame with `endFrame`. Every reader in the frame sees it, and no reader has to clear it for the others. The pointer's steps and the wheel's notches add up within a frame, because one frame can contain several. What arrives in a `pump()` shows up in the first frame, except for the pointer's movement.

## The frame pacer

**A frame is paced from the last frame's deadline, not from its own start.** Otherwise the time spent presenting and handling events between frames would be added to every period, and the loop would run slow. After a frame that took too long, the pace starts again from that moment, so a stall is not followed by a burst of short frames.

**The pacer sleeps until the last millisecond and spins through it,** because a sleep wakes up to one tick of the scheduler late. `sleepUntil` offers the same wait for a time of the caller's own, and leaves the frames' pace alone.

**On Windows a plain sleep is too coarse.** It wakes on a 15.6 ms tick, so the pacer asks for a 1 ms tick for the whole process while it lives, and the program's other sleeps wake on it too. Windows 11 may still hold a process that owns a window to the coarse tick while none of its windows is seen or heard. The pacer therefore sleeps on a high-resolution waitable timer. If Windows refuses the timer, the pacer logs that once and sleeps plainly.

## Threads

The pool is made on first use. Its default size, which the [README](../README.md#the-thread-pool) gives, leaves room for the process's other threads. It has a worker on one CPU too, so that a batch goes on while its caller does something else. On Linux the main thread's affinity decides which cores count, because that is what `taskset` sets, so the size is the same whichever thread uses the pool first. If the system names no cores, the logical CPUs are counted instead and a warning says so.

Once made, the pool never changes its size, because its workers are already running work that was split for them. That is why `startPool()`, which gives it another size, comes before its first use.

- **A wait is for one batch, never for everything.** The pool runs background tasks too, and a wait for all work in flight would hold a frame behind a file read.
- **Handing work over never waits.** Queuing a batch or a task and claiming an index take no lock. With a lock, a caller on a busy machine could wait for milliseconds on a thread that the system paused while it held the lock. A condition variable's notify can wait the same way. So a batch is queued in one of the pool's slots, and an atomic count there hands out its indices. A task is pushed onto a lock-free stack, and the thread that looks for a task moves the stack into the queue, under a lock that no hand-off takes. An idle worker sleeps on a word in memory (a futex on Linux, `WaitOnAddress` on Windows), which a hand-off counts up and wakes. A waiter sleeps on its slot's count of unfinished indices, and the last index wakes it. The only thing a caller still waits for is an index that another thread is running.
- **Batches go first.** A worker looks for an unclaimed index before it takes a task, because a caller is waiting for a batch and nobody waits for a task. Only a caller that waits queues a batch, so the tasks are not held up for long.
- **A thread that waits can work instead.** `runQueued()` runs on its caller what a worker would take next. A tool's main thread that waits for its loads can then use the core that the pool leaves free. A frame's thread never calls it, because a task runs for as long as it takes.
- **A batch allocates nothing.** It borrows its task. While it is queued, what the workers read is in the pool's slot and not in the caller's memory, so a worker that comes late touches nothing the caller may have destroyed. The caller claims indices too while it waits.
- **A batch that nobody has waited for waits as it is destroyed.** Its work uses what its holder owns. Without the wait, a throw after `addBatch` or a holder destroyed early would leave a worker in memory that is gone. A throw of the work has nobody to go to by then, so it is logged.
- **A batch queued from a worker runs on its waiter alone,** because the other workers are busy and its indices would only come back to it. `addBatch` names the other batches that do.
- **The waiter gets the throw of the lowest index,** whichever thread threw first, so a run that fails reports the same error each time.
- **A task's throw is logged by the thread that ran it,** because nobody waits for the task. Tasks are held as `std::packaged_task`, so a move-only task is accepted.
- **`shutdownPool()` drops the queued tasks but not a queued batch,** which its waiter finishes. A `parallelFor` on another thread therefore still runs every index while the pool shuts down.
- **The pool is never destroyed.** When a program calls `exit`, Windows ends the workers before it destroys the static objects of a DLL, so a destructor that joined the workers would wait there for good. Without a destructor the program ends at once, whichever thread calls `exit`, and the tasks that still run are cut off. On Linux they run on while the program's static objects are destroyed. So a static object that a task uses is made in storage that nothing destroys, as the pool is, or the program calls `shutdownPool()` first.
- **A pool without workers still runs its tasks.** `startPool(0)` keeps every loop and batch on its caller, in the order of its indices, as a program without threads would run them, so that a run on workers can be compared with it. Nobody waits for a task, so one thread is kept for the tasks, and it never takes a loop's index.
- **Where the system starts no thread, a task runs on its caller,** as loops and batches do. A task that was queued there would never run, and a program that looks for its result would wait forever.

**`parallelFor(count, grain, function)`** queues its chunks at once, because its caller knows that the items are worth it. When a chunk throws, the rest of that chunk is skipped and every other chunk still runs, because the queued chunks use the caller's frame. The caller's own chunk is the lowest, so its throw is the one rethrown when others threw too.

**`parallelFor(count, function)` finds out whether a loop is worth a hand-off.** A count of items cannot tell: that takes what an item costs and what waking a worker costs, and both are measured as the program runs.

- **What an item costs** the caller measures on the loop itself (`LoopPace`). It starts alone and looks at the clock after 1, 2, 4 and so on items, each step twice the last, as in exponential search (Bentley and Yao 1976), so the looks grow with the logarithm of its count. When the items that the workers would take off it last longer than a hand-off, at that pace, the rest is queued. So a short loop ends on its caller with no system call made, and a loop of two items never looks at the clock. After the last look, up to about half the loop runs on its caller unmeasured: steps of half what is left at most looked there too, and made loops of every size slower. Part of the time of a look is its own, or a cold cache's. Each look covers more items than the last one, so an item is taken to cost what the additional ones took. Only a look that took as long as a hand-off counts whole.
- **What a hand-off costs** the pool measures each time a batch wakes sleeping workers (`HandOffClock`). Each woken worker's wake holds back its share of the work, so the wakes count shared over the threads. The caller also waits for a wake of its own when a worker ends last, taken to be as long as the first worker's. A worker that is up only after the work was done counts as long as the work took. Means follow the machine as its load changes, and one late worker raises one by half at most. Once what the loops kept on their caller since could have saved adds up to the cost, it is forgotten, by the break-even rule of ski rental (Karlin, Manasse, Rudolph and Sleator 1988). A kept loop could have saved what the workers would have taken off it, less what waking them takes the caller, so a loop too light for any hand-off adds nothing. Until the next hand-off, one costs what waking the workers takes the caller, and the next loop that could save more is shared and measures it again, into the means. When the cost found would still keep the heaviest of those loops, the next forgetting waits for twice as much, as in binary exponential backoff (Metcalfe and Boggs 1976), so a cost that holds is measured again ever more rarely.
- **The rest is cut into pieces that shrink** (`Pieces`). Each round of pieces, one for each thread, takes half of what is left, so the long pieces come first and no thread is left alone with one at the end. The last ones are so short that a thread's share of a hand-off covers one for every thread, or hold a single item when that takes longer. Shorter ones would cost more in claims than the threads wait for each other at the end. Which items a piece holds follows from its number alone, so claiming a piece is claiming an index.

When an item throws, the rest of its piece is skipped. The pieces are in the order of their items, so the throw of the lowest piece is that of the lowest index.

**GCC for Windows would destroy a thread's own objects too late.** It allocates each `thread_local` object for its thread, and frees that memory as the thread ends. The C runtime destroys the objects only after that, so a `std::vector` among them frees an address that is no longer its own, and now and then the program ends there. The library therefore defines the function that registers such an object (`thread_local_objects.cpp`). The linker then does not take the C runtime's, and each object is destroyed while its memory stands. A dynamic library that gave a thread an object stays loaded until that object is destroyed, as on Linux. All of this holds for a program that links `vkm_platform`, without a call.

## Processes

### A child process

**Its output is two pipes.** Both are read on one thread of the object's own, so a program that fills one pipe never waits for a reader of the other. Standard error is what the program says while it runs, and a caller polls it with `takeOutput()` from its frame. Standard output is a tool's answer, and `answer()` gives it whole once the program has exited. Its input is empty. This process's own input could be a terminal, which stops a reader of another group, or a pipe that never ends.

**A program can be talked with.** `converse()` gives it an input that `write()` fills, and `takeAnswer()` gives what it answered so far. A write goes straight to the system, which holds some 64 KB, so it returns at once while the program reads. For a program that has stopped reading it waits no longer than the grace, and then ends the input, because half a message is left in it. On Linux the input is a socket and not a pipe, because a write to a pipe whose reader has gone raises SIGPIPE.

**It inherits only its three standard handles.** Another inheritable handle of this process would stay open in the program for as long as it runs. That could be the pipe of another `ChildProcess` that is just starting, whose reader would then never see its end. It could be a socket opened without close-on-exec, whose port a server could then not bind again.

**Its name is a path,** even when it is a bare name, and it starts at this process's working folder. A search would find a program that someone planted ahead of the one meant.

**`stop()` ends the program and everything it started.** The program runs in a group of its own on Linux and in a job on Windows. `stop()` asks the group, waits while any of it runs, for as long as the object's grace at most, and then ends what is left. The policy is written once, over a few calls that each platform defines.

- On Linux, asking is SIGTERM to the group. The program starts with SIGTERM at its default, whatever this process does with the signal, so a program that does not handle it ends at once.
- On Windows, asking sets the stop event of each process in the job that holds one (`listenForStop`). Each process is held open while it is asked, so its id cannot name another one. If none holds an event, the job is ended at once.
- The group is asked even after the program has exited, because what it started may still run.
- The wait ends with the group. On Windows the job says when its last process has ended. On Linux the kernel tells of the program's own end (a pidfd), and of nobody else's. For what the program started and left, `stop()` looks again after as long as it has waited already, so it notices an end within twice its time.

**The reader must notice that the program has exited.** A daemon that the program left behind can hold the pipes open forever. So the reader waits for the program's end and for both pipes in one call (`poll` with a pidfd on Linux, `WaitForMultipleObjects` over overlapped pipes on Windows), and it sleeps while nothing happens. Once the program has exited, it reads what each pipe holds at that moment, and nothing written later. A pidfd takes Linux 5.3, so `start()` fails and says so on an older kernel.

**On Linux the reader never reaps the program.** The program's id is also its group's id. `stop()` reaps it, so however long after the exit it is called, it still reaches that group and nothing else.

**A batch file runs through cmd.exe,** which reads its line again and acts on `&`, `|` or `=` outside quotes. Every argument is quoted there. An argument with a character that quotes do not protect (a quote, a `%`, a line break) is refused and not run.

### A program in a terminal of its own

**The program believes that a person sits there.** It gets a pseudo terminal, so it asks its questions, draws in color and lets a line be edited as in any terminal. `TerminalProcess` carries the bytes. What they mean, and how a key is written, is for its user to know.

**No thread reads it.** The system keeps what the program wrote until a frame takes it, some 14 KB on Linux and 64 KB on Windows, and holds the program back while that is full. So there is no lock, and no output that piles up in memory. The price is that a flood of text lasts longer than it would with a thread.

**It is asked to stop by closing its terminal,** because a shell that a person types into ignores SIGTERM. The system then tells the program and what runs in front in the terminal: with SIGHUP on Linux, with the close event on Windows. The same happens when this process dies, so there is no signal of the parent's death. There is no job either, which would also end the browser that a login has opened. What a shell started in the background is the shell's to end.

**The program's own end counts, and not the terminal's.** Something that the program left behind can hold the terminal open forever. So `takeOutput()` asks the system whether the program has exited, and then gives what the terminal still holds.

**On Windows a thread closes the console,** because before Windows 11 24H2 that call returns only once the console has ended. The console first draws what is left, and may wait forever for a reader that has gone. So `takeOutput()` reads it meanwhile, and after `stop()` a second thread does, which drops it. The calls of such a console came with Windows 10 1809. They are looked up as the program runs, so a program that links the library starts on an older Windows too, and only `start()` fails there.

**A child process starts through the same code** (`detail/program_start`), so names, arguments, batch files, refusals and inherited handles are alike. On Linux the new process shares this one's memory until its program runs (`vfork`), because to copy the memory of a process that holds gigabytes would take longer than a frame. `posix_spawn` shares it too, but can neither end the program with this process nor hand it a terminal that has no name.

### A dynamic library's copy

`loadCopy` loads a copy, so that the original can be rebuilt while the program runs.

**The copy's name** is `<stem>.loaded.<pid>.<n><extension>`, beside the original. The process id keeps two processes apart, and `n` is new for each copy a process makes. An ended process that had the same id may have left a copy with the same name. So `loadCopy` tries one name more than the number of copies that the sweep below leaves, and one of them must be free.

**Old copies are deleted first.** `unload()` deletes its own copy, but a process that died leaves its copy behind. Before it copies, `loadCopy` deletes the copies of processes that no longer run, and any file with a copy's name that names no process. It leaves the copies of running processes, this one included, because such a process may be between making its copy and loading it. It asks the system whether a process runs, with `kill(pid, 0)` on Linux and `OpenProcess` on Windows. A process it may not ask about counts as running. On Windows a copy that another program holds open also stays.

**A read-only folder loads the original in place.** An installed program's folder takes no new file. An error code cannot tell such a folder from a library that a linker holds open, so `loadCopy` finds out by trying to create a file. After any other failure to copy, it loads nothing, because the loaded original would block its own rebuild. Both cases are logged once, by `loadCopy`.

On Linux a library is opened with `RTLD_NOW | RTLD_LOCAL`. A missing symbol then fails at the load, and a library that is loaded again stays apart from the one before.

**What a library needs may lie beside it.** On Linux the library says so itself, with `$ORIGIN` as its search path. On Windows the program decides, so `load` asks for the library's own folder, the program's and the system's. It leaves out `PATH`, because a library that is found there on one machine is missing on the next. Windows then says only that something is missing. So `load` reads the list of what each library needs, beginning with the one that did not load, and names the first that is in none of these folders.

### A connection on this computer

A `LocalListener` is a socket on 127.0.0.1, on a port that the system chooses. Windows and Linux both have it, and a program in any language can call it. Nothing from outside the computer reaches it.

**Every program on this computer does reach it,** whichever user runs it, and so does a page that is open in a browser. That is why a caller must say a word, as its first line. A listener's owner makes the word up anew each time, and puts it with the port in a file that only its user can read. A browser's first line is that of a web request, so it is hung up on.

**A caller that says nothing is hung up on after five seconds.** Up to four such callers are held at once and the next ones wait in the system's queue, so nobody can use up the files that this process may have open.

**Nothing waits.** `send` hands the system what it takes, and `receive` goes on with the rest each time it is called. A line that comes in has a limit, given by the caller, because a sender that never ends its line would otherwise fill the memory.

### A file's claim

A `FileLock` is a lock that the system holds, `flock` on Linux and `LockFileEx` on Windows, and not a mark in the file. That is how the claim ends with its process, even in a crash. A claim that waits blocks in that call, so the system wakes it when the holder lets go, and it looks at nothing meanwhile.

A Windows lock is mandatory: it blocks the reads and writes of every other handle, even in the same process. A claimed log could then not be written. So the lock is on one byte that lies past the end of any real file.

### A file's flush

`flushToDisk` calls `fsync` on Linux and `FlushFileBuffers` on Windows. It opens the file by its path, which is enough: the system then writes all that it has of the file in memory, whichever handle that came from. Nobody can say beforehand how long that takes, because the disk may first have other writes to finish.

A program that renames a new file over an old one, and needs one of the two after a power cut, flushes the new one before the rename. Otherwise the disk may hold the new name before the new file's data, and a power cut in between can leave an empty file. A program that cannot wait may rename first and flush on another thread. That makes the time in which a cut can hurt short, and does not end it.

### A file's replacement

A rename puts a new file in an old one's place in one step, and on Linux nobody who has the old one open is in its way. On Windows everybody is, so `replaceFile` does more there.

- **It finds out what is in the way.** Windows gives one answer, "access denied", for a folder, for a read-only file and for a file that is open. Only the last one passes, so only then is the rename tried again. Opening the target for its deletion tells which it is.
- **It replaces a file that is open,** if everyone who has it open lets it be deleted. The plain rename cannot do that, but a rename by the rules of POSIX can (`FILE_RENAME_FLAG_POSIX_SEMANTICS`), on a file system that knows it. `flushToDisk` opens a file so, and is therefore not in the way of the next write there.
- **It looks again** for the rest, as Windows tells nobody when a file is closed.

### A file's removal

On Linux a deleted file loses its name at once, and whoever has it open goes on reading it. On Windows the name can stay until the last of them has closed the file, and nothing new can get that name before. `flushToDisk` has a file open for a moment, so a file that was just saved could still be seen after its deletion. `removeFile` deletes it by the rules of POSIX (`FILE_DISPOSITION_FLAG_POSIX_SEMANTICS`), which frees the name at once. A file system that does not know them deletes the file in the old way.

### This process

`executableDir` asks the system (`/proc/self/exe`, `GetModuleFileNameW`).

**The user's folders** come from the environment variables that `process/this_process.h` names. A relative XDG folder is ignored, as the XDG Base Directory spec asks. On Windows the variables are read as wide text, which is what a path is there, so the code page does not matter. `userDocumentsDir` asks the Windows shell (`SHGetKnownFolderPath`), so it finds a Documents folder that its owner moved, for example to a synced drive.

**A stop request** is heard through handlers that `listenForStop()` installs, one for each request its header names. Windows has no SIGTERM between processes, so there it also opens an event named after the process, which `ChildProcess::stop` sets. Each handler only sets a lock-free flag, and `stopRequested()` reads it.

When a console closes, Windows ends the process as soon as its handler returns. That handler therefore waits until the process has left by itself, or until the few seconds that Windows allows are over.

### A crash's report

`reportCrashes` installs a handler, and the crashed thread writes the report from inside it. The crash may have broken the heap, or may hold a lock, so the report's text uses no allocation and none of the program's locks. On Linux the code works out the date in the file's name by hand, because the C library's calendar may take a lock.

**The report is written piece by piece,** straight to its file. So its text has no limit, and a crash inside the report leaves every piece before it. Only the number of frames has one, because a stack overflow's stack has no useful end.

**What is written first.** The handler first asks vkmLog to write out the lines it already has (`Log::flushAtCrash`), and the report says if that failed. Then the report says what crashed, before it reads the stack. Naming a frame's module asks the system's loader, which takes its own lock, so a crash inside the loader may leave a report without a stack.

**When more than one thread crashes,** the first one writes the report. The others wait in their handlers, so that they neither end the process early nor write over the report. They wait while the report goes on: the reporting thread counts its steps, which are the log written out, each piece of the report and each callback of the minidump. When no step comes for as long as vkmLog waits for the slowest disk (`Log::CRASH_WAIT`), the others go on, because the report may be stuck on a loader lock that their own crash holds. A crash inside the report comes back on the reporting thread, which writes no second report. On Linux there is one exception. The system holds back the signal that is being handled, so a crash inside the report that raises the same signal ends the process at once.

**A stack overflow** needs stack of its own to be reported on. The thread that called `reportCrashes` and each of the pool's workers keep 64 KiB for it (`CrashStack`), and no other thread does. On Windows the minidump is written on it too, and the test of an overflow checks that the minidump is whole. On Linux the kernel first puts the processor's registers there, so what it needs for them comes on top. AddressSanitizer makes every frame on it larger, and writes its own report on it after this one.

**On Linux:**

- The handler hands the signal back to whatever handled it before. An earlier handler, such as a profiler's or a sanitizer's, sees a fault as the system gave it, because the fault happens again when this handler returns. In any other case the signal is raised again, so with no earlier handler the process ends as the crash would have ended it.
- `backtrace` reads the stack. The handler's own frames at the top are left out, if the unwinder reaches the frame where the crash stopped.
- Each address is given as its module's file states it, which is the address less the module's load bias. `addr2line -e` reads it against the module's symbols. Below the top, every address is a return address less one, so it names the call and not the line after it. If the module exports a symbol near the address, the report names that too.

**On Windows:**

- An exception that nothing handles reaches the filter, and `abort()` reaches the handler of its signal. Both write the same text. Afterwards the filter hands the exception to the filter installed before it, or lets the system end the process. The abort's handler calls the handler before it.
- The modules' unwind tables lead from frame to frame, starting where the crash stopped. Some functions have no table entry: Clang writes none for a leaf function that keeps no frame. The x64 rules say that such a function's return address is at the top of the stack, so the walk reads it there. For an abort, the walk starts in the handler of its signal, and the report leaves that handler's own frames out.
- Each address is an offset in its module, which `llvm-addr2line --relative-address` reads.
- A minidump is written beside the report, with `MiniDumpWriteDump`. It runs inside the crashed process and may allocate, so it comes after the text.

**A jump to a place with no code** is a special case on both systems. A call through a null, dangling or data pointer faults while it fetches the instruction. There is no frame to unwind from, and the unwinder could fault when it reads that place. The report then lists the top and the return address on the stack, which is the caller's if it was a call. It says that the frames below are not read.

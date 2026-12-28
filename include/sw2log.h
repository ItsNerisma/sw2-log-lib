#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Name of the running NSO or NRO, read from the module name that the libounce
 * linker embeds in it: the ELF file name without its extension, unless the
 * link passes -Wl,--nx-module-name=<name>. Returns "unnamed" when the embedded
 * name cannot be used as a folder name, and "host" in host builds. The string
 * stays valid for the life of the process. */
const char* logName(void);

/* Names a sub-stream inside this app's log folder. With a component set, the
 * day file becomes /switch/<logName()>/logs/YYYY-MM-DD-<component>.log instead
 * of .../YYYY-MM-DD.log. Use it so two processes that share one app folder (the
 * mounter and the stub it embeds) write to separate files. Call it once before
 * the first logLine(). An empty or unusable name clears it. */
void logSetComponent(const char* component);

/* Opens the clock and SD sessions early. logLine() does the same lazily, so a
 * program can skip logInitialize(). Failures are ignored: logging never
 * changes the caller's outcome. */
void logInitialize(void);

/* Appends one formatted line to /switch/<logName()>/logs/YYYY-MM-DD.log (UTC):
 * "[YYYY-MM-DDTHH:MM:SSZ] message\n". A message longer than the 512-byte
 * buffer is truncated. Lines on the same UTC day append to the same file and
 * a day change opens the next file; old files are never deleted. A missing
 * clock or a failed SD write drops the line silently. Calls from several
 * threads are serialized. */
#if defined(__GNUC__)
void logLine(const char* format, ...) __attribute__((format(printf, 1, 2)));
#else
void logLine(const char* format, ...);
#endif

/* Closes the SD, clock and service sessions opened by this module. Safe to
 * call when nothing was opened. */
void logClose(void);

#ifdef __cplusplus
}
#endif

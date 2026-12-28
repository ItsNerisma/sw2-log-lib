# sw2-log-lib

Shared SD card logger for Switch 2 homebrews built with libounce. Each NSO or
NRO appends timestamped UTC lines to `/switch/<name>/logs/YYYY-MM-DD.log`: one file
per UTC day, never deleted. A missing clock or a failed SD write drops the line
without affecting the program.

## Use it in a homebrew

Keep this checkout next to the homebrew, or set `SW2LOG` to its path:

```make
.DEFAULT_GOAL := all
SW2LOG ?= ../sw2-log-lib
include $(SW2LOG)/sw2log.mk

CFLAGS += $(SW2LOG_CFLAGS)

build/homebrew.elf: src/main.c $(SW2LOG_LIB) $(SW2LOG_HEADERS) Makefile
	$(CC) $(CFLAGS) -specs=$(SDK)/switch.specs -Wl,--nx-module-name=my-homebrew \
	    src/main.c $(SW2LOG_LIB) -L$(SDK)/lib -lounce_core -o $@
```

```c
#include "sw2log.h"

logLine("%s started", logName());
logClose();
```

`make` in the homebrew rebuilds the library when its sources change, then
relinks. Put `$(SW2LOG_LIB)` before `-lounce_core` or `-lnx`.

## Log folder name

`<name>` is the module name that the libounce linker embeds in the binary. It
defaults to the ELF file name without its extension: `mounter.elf` logs to
`/switch/mounter/logs/`. Pass `-Wl,--nx-module-name=<name>` to choose another name,
notably when the output is the generic `homebrew.elf`. Renaming the NSO or NRO
file afterwards does not change the folder.

Names may contain up to 63 ASCII letters, digits, `-`, `_` and `.`, and cannot
start with a dot. Any other name logs to `/switch/unnamed/logs/`.

## Sharing one folder

Two binaries that belong to the same app (for example the mounter and the stub
it embeds) can share an app folder: give them the same module name, then let
one call `logSetComponent("stub")` before its first `logLine()`. Its day file
becomes `.../logs/YYYY-MM-DD-stub.log`, separate from the plain
`.../logs/YYYY-MM-DD.log`, so the two processes never append to the same file.

## Host tests

Link `$(SW2LOG_HOST_LIB)` instead. It has the same functions, but writes nothing.

## Build

`make` builds both archives, `make check` checks the syntax and `make clean`
removes `build/`. Building requires devkitA64 and libounce under `DEVKITPRO`
(default `/opt/devkitpro`) and a host C compiler.

## License

[MIT](LICENSE)

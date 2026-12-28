#include "sw2log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#if defined(__SWITCH__)

#include <stdatomic.h>
#include <switch.h>

#define LOG_LINE_BYTES 512u
#define LOG_ENTRY_BYTES 576u
#define LOG_NAME_BYTES 64u
#define LOG_COMPONENT_BYTES 32u

/* switch.ld places .nx-module-name first in rodata. The linker fills it with a
 * zero word, the name length in bytes, then the name. */
typedef struct {
    u32 zero;
    u32 nameLength;
    char name[];
} LogModuleName;

extern const LogModuleName __rodata_start
    __attribute__((visibility("hidden")));

/* Weak, so that logging does not link libounce's time module into programs that do
 * not use it. */
#pragma weak timeGetServiceSession_SystemClock

static atomic_flag g_logLock = ATOMIC_FLAG_INIT;
static char g_logName[LOG_NAME_BYTES];
// Optional sub-stream within one app's folder: when set, the day file becomes
// <date>-<component>.log, so two processes that share an app folder (the
// mounter and its stub) never append to the same file.
static char g_logComponent[LOG_COMPONENT_BYTES];
static bool g_logReady;
static bool g_logSmOpen;
static bool g_logFsOpen;
static bool g_logSdOpen;
static bool g_logTimeOpen;
static bool g_logClockOpen;
static FsFileSystem g_logSd;
static Service g_logTime;
static Service g_logClock;
static char g_logFilePath[FS_MAX_PATH];
static bool g_logFileKnown;
static s64 g_logFileSize;

typedef struct {
    unsigned year;
    unsigned month;
    unsigned day;
    unsigned hour;
    unsigned minute;
    unsigned second;
} LogDate;

static void logLock(void) {
    while (atomic_flag_test_and_set_explicit(&g_logLock,
                                             memory_order_acquire)) {
        svcSleepThread(1000000ll);
    }
}

static void logUnlock(void) {
    atomic_flag_clear_explicit(&g_logLock, memory_order_release);
}

static bool logNameCharacterIsSafe(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
}

static bool logCopyModuleName(void) {
    const u32 length = __rodata_start.nameLength;
    if (__rodata_start.zero != 0u || length == 0u ||
        length >= sizeof(g_logName) || __rodata_start.name[0] == '.') {
        return false;
    }
    for (u32 i = 0; i < length; i++) {
        if (!logNameCharacterIsSafe(__rodata_start.name[i])) {
            return false;
        }
    }
    memcpy(g_logName, __rodata_start.name, length);
    g_logName[length] = '\0';
    return true;
}

static const char* logNameLocked(void) {
    if (g_logName[0] == '\0' && !logCopyModuleName()) {
        (void)snprintf(g_logName, sizeof(g_logName), "unnamed");
    }
    return g_logName;
}

// Civil UTC date from Unix days (Howard Hinnant's algorithm). libnx's time
// helpers need more service sessions; the log only needs this conversion.
static void logDateFromEpoch(u64 epochSeconds, LogDate* out) {
    const u64 days = epochSeconds / 86400u;
    const u64 secondsOfDay = epochSeconds % 86400u;
    out->hour = (unsigned)(secondsOfDay / 3600u);
    out->minute = (unsigned)((secondsOfDay / 60u) % 60u);
    out->second = (unsigned)(secondsOfDay % 60u);

    const u64 shifted = days + 719468u;
    const u64 era = shifted / 146097u;
    const unsigned dayOfEra = (unsigned)(shifted - era * 146097u);
    const unsigned yearOfEra =
        (dayOfEra - dayOfEra / 1460u + dayOfEra / 36524u -
         dayOfEra / 146096u) / 365u;
    const unsigned dayOfYear =
        dayOfEra - (365u * yearOfEra + yearOfEra / 4u - yearOfEra / 100u);
    const unsigned monthPrime = (5u * dayOfYear + 2u) / 153u;
    out->day = dayOfYear - (153u * monthPrime + 2u) / 5u + 1u;
    out->month = monthPrime < 10u ? monthPrime + 3u : monthPrime - 9u;
    out->year = (unsigned)(yearOfEra + era * 400u +
                           (out->month <= 2u ? 1u : 0u));
}

// Returns the clock that libounce opened for the program, or NULL. An NRO has one by
// default, and SM then refuses it a second time:u session.
static Service* logProgramClock(void) {
    if (timeGetServiceSession_SystemClock == NULL) {
        return NULL;
    }
    Service* clock = timeGetServiceSession_SystemClock(TimeType_UserSystemClock);
    return clock != NULL && serviceIsActive(clock) ? clock : NULL;
}

// time:s is declared by system NPDMs such as migration; time:u covers regular
// applications. Try both through the normal sm: session first.
static bool logOpenTimeLocked(void) {
    static const char* const candidates[] = {"time:u", "time:s"};
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (R_FAILED(smGetService(&g_logTime, candidates[i]))) {
            continue;
        }
        const Result rc = serviceDispatch(
            &g_logTime, 0, .out_num_objects = 1, .out_objects = &g_logClock);
        if (R_SUCCEEDED(rc)) {
            g_logTimeOpen = true;
            g_logClockOpen = true;
            return true;
        }
        serviceClose(&g_logTime);
    }

    // A CivSwitchNativeLoader child sees an sm: proxy whose master is the FS
    // process. If that master cannot see a time service, a private sm: session
    // registered under this process's own NPDM still can (migration declares
    // time:s); ask the real sm: port directly.
    Handle smHandle = INVALID_HANDLE;
    if (R_FAILED(svcConnectToNamedPort(&smHandle, "sm:"))) {
        return false;
    }
    Service sm;
    serviceCreate(&sm, smHandle);
    u64 pidPlaceholder = 0;
    Result rc = serviceDispatchIn(&sm, 0, pidPlaceholder, .in_send_pid = true);
    bool opened = false;
    if (R_SUCCEEDED(rc)) {
        for (size_t i = 0;
             i < sizeof(candidates) / sizeof(candidates[0]) && !opened;
             i++) {
            Handle timeHandle = INVALID_HANDLE;
            SmServiceName serviceName = smEncodeName(candidates[i]);
            rc = serviceDispatchIn(
                &sm, 1, serviceName,
                .out_handle_attrs = {SfOutHandleAttr_HipcMove},
                .out_handles = &timeHandle);
            if (R_FAILED(rc)) {
                continue;
            }
            Service time;
            serviceCreate(&time, timeHandle);
            rc = serviceDispatch(&time, 0, .out_num_objects = 1,
                                 .out_objects = &g_logClock);
            if (R_SUCCEEDED(rc)) {
                g_logTime = time;
                g_logTimeOpen = true;
                g_logClockOpen = true;
                opened = true;
            } else {
                serviceClose(&time);
            }
        }
    }
    serviceClose(&sm);
    return opened;
}

static bool logOpenLocked(void) {
    if (g_logReady) {
        return true;
    }
    if (!g_logSmOpen && R_SUCCEEDED(smInitialize())) {
        g_logSmOpen = true;
    }
    if (!g_logSmOpen) {
        return false;
    }
    if (!g_logFsOpen && R_SUCCEEDED(fsInitialize())) {
        g_logFsOpen = true;
    }
    if (!g_logFsOpen) {
        return false;
    }
    if (!g_logSdOpen && R_SUCCEEDED(fsOpenSdCardFileSystem(&g_logSd))) {
        g_logSdOpen = true;
    }
    if (!g_logSdOpen) {
        return false;
    }
    g_logReady = true;
    return true;
}

static bool logReadTimeLocked(u64* outEpoch) {
    // Look again for each line: the program can open or close its clock at any time.
    Service* clock = logProgramClock();
    if (clock == NULL) {
        if (!g_logTimeOpen && !logOpenTimeLocked()) {
            return false;
        }
        clock = &g_logClock;
    }
    u64 epoch = 0;
    if (R_FAILED(serviceDispatchOut(clock, 0, epoch))) {
        return false;
    }
    *outEpoch = epoch;
    return true;
}

static bool logEnsureDirectoryLocked(const char* path) {
    FsDirEntryType type = FsDirEntryType_File;
    if (R_SUCCEEDED(fsFsGetEntryType(&g_logSd, path, &type))) {
        return type == FsDirEntryType_Dir;
    }
    // Another process may create the directory between the two calls.
    if (R_FAILED(fsFsCreateDirectory(&g_logSd, path))) {
        if (R_FAILED(fsFsGetEntryType(&g_logSd, path, &type))) {
            return false;
        }
        return type == FsDirEntryType_Dir;
    }
    return true;
}

static void logResetFileLocked(void) {
    memset(g_logFilePath, 0, sizeof(g_logFilePath));
    g_logFileKnown = false;
    g_logFileSize = 0;
}

// Opens and closes the day file for each line so another process (for example
// the web file manager) can read the log while this process runs. Directory
// checks and the append offset are cached across lines; a failure drops the
// cache so the next line reopens and rescans the file. The cached offset is
// not atomic across processes.
static bool logWriteLocked(const LogDate* date, const char* entry,
                           size_t length) {
    // Each app logs under its own /switch/<app>/logs/ folder, where <app> is the
    // module name. libounce wants the full zero-padded FS_MAX_PATH buffer, so
    // the three directory levels are kept static and cleared before each use.
    // They stay off small thread stacks; the log lock protects them.
    static const char switchDir[FS_MAX_PATH] = "/switch";
    static char appDir[FS_MAX_PATH];
    static char logsDir[FS_MAX_PATH];
    const char* name = logNameLocked();
    memset(appDir, 0, sizeof(appDir));
    memset(logsDir, 0, sizeof(logsDir));
    (void)snprintf(appDir, sizeof(appDir), "/switch/%s", name);
    (void)snprintf(logsDir, sizeof(logsDir), "/switch/%s/logs", name);
    char path[FS_MAX_PATH] = {0};
    const int pathLength =
        g_logComponent[0] != '\0'
            ? snprintf(path, sizeof(path),
                       "/switch/%s/logs/%04u-%02u-%02u-%s.log", name,
                       date->year, date->month, date->day, g_logComponent)
            : snprintf(path, sizeof(path), "/switch/%s/logs/%04u-%02u-%02u.log",
                       name, date->year, date->month, date->day);
    if (pathLength <= 0 || (size_t)pathLength >= sizeof(path)) {
        return false;
    }
    if (strcmp(g_logFilePath, path) != 0) {
        logResetFileLocked();
        if (!logEnsureDirectoryLocked(switchDir) ||
            !logEnsureDirectoryLocked(appDir) ||
            !logEnsureDirectoryLocked(logsDir)) {
            return false;
        }
        (void)snprintf(g_logFilePath, sizeof(g_logFilePath), "%s", path);
    }

    // Write alone only permits writes within the existing file size.
    const u32 mode = FsOpenMode_Write | FsOpenMode_Append;
    FsFile file;
    Result rc = fsFsOpenFile(&g_logSd, path, mode, &file);
    if (R_FAILED(rc)) {
        rc = fsFsCreateFile(&g_logSd, path, 0, 0);
        if (R_FAILED(rc)) {
            logResetFileLocked();
            return false;
        }
        rc = fsFsOpenFile(&g_logSd, path, mode, &file);
        if (R_FAILED(rc)) {
            logResetFileLocked();
            return false;
        }
        g_logFileKnown = false;
    }
    if (!g_logFileKnown) {
        s64 size = 0;
        rc = fsFileGetSize(&file, &size);
        if (R_FAILED(rc) || size < 0) {
            (void)fsFileClose(&file);
            logResetFileLocked();
            return false;
        }
        g_logFileSize = size;
        g_logFileKnown = true;
    }
    rc = fsFileWrite(&file, g_logFileSize, entry, length,
                     FsWriteOption_Flush);
    if (R_SUCCEEDED(rc)) {
        rc = fsFsCommit(&g_logSd);
    }
    (void)fsFileClose(&file);
    if (R_FAILED(rc)) {
        logResetFileLocked();
        return false;
    }
    g_logFileSize += (s64)length;
    return true;
}

const char* logName(void) {
    logLock();
    const char* name = logNameLocked();
    logUnlock();
    return name;
}

void logSetComponent(const char* component) {
    logLock();
    size_t out = 0;
    if (component != NULL) {
        for (size_t i = 0; component[i] != '\0' &&
                           out + 1u < sizeof(g_logComponent); i++) {
            if (!logNameCharacterIsSafe(component[i])) {
                out = 0;  // An unusable name logs to the plain day file.
                break;
            }
            g_logComponent[out++] = component[i];
        }
    }
    g_logComponent[out] = '\0';
    logResetFileLocked();  // The day file path depends on the component.
    logUnlock();
}

void logInitialize(void) {
    logLock();
    (void)logOpenLocked();
    logUnlock();
}

void logLine(const char* format, ...) {
    if (format == NULL) {
        return;
    }
    char message[LOG_LINE_BYTES];
    va_list args;
    va_start(args, format);
    const int written = vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (written < 0) {
        return;
    }
    size_t messageLength =
        (size_t)written < sizeof(message) ? (size_t)written
                                          : sizeof(message) - 1u;
    while (messageLength > 0u &&
           (message[messageLength - 1u] == '\n' ||
            message[messageLength - 1u] == '\r')) {
        messageLength--;
    }
    message[messageLength] = '\0';

    logLock();
    if (!logOpenLocked()) {
        logUnlock();
        return;
    }
    u64 epochSeconds = 0;
    if (!logReadTimeLocked(&epochSeconds)) {
        logUnlock();
        return;
    }
    LogDate date;
    logDateFromEpoch(epochSeconds, &date);

    char entry[LOG_ENTRY_BYTES];
    const int entryLength = snprintf(
        entry, sizeof(entry), "[%04u-%02u-%02uT%02u:%02u:%02uZ] %s\n",
        date.year, date.month, date.day, date.hour, date.minute, date.second,
        message);
    if (entryLength <= 0) {
        logUnlock();
        return;
    }
    size_t entryUsed = (size_t)entryLength;
    if (entryUsed >= sizeof(entry)) {
        entryUsed = sizeof(entry) - 1u;
    }
    (void)logWriteLocked(&date, entry, entryUsed);
    logUnlock();
}

void logClose(void) {
    logLock();
    logResetFileLocked();
    if (g_logClockOpen) {
        serviceClose(&g_logClock);
        g_logClockOpen = false;
    }
    if (g_logTimeOpen) {
        serviceClose(&g_logTime);
        g_logTimeOpen = false;
    }
    if (g_logSdOpen) {
        fsFsClose(&g_logSd);
        g_logSdOpen = false;
    }
    if (g_logFsOpen) {
        fsExit();
        g_logFsOpen = false;
    }
    if (g_logSmOpen) {
        smExit();
        g_logSmOpen = false;
    }
    g_logReady = false;
    logUnlock();
}

#else

// Host builds compile this module for tests and local runs; the SD log has no
// host equivalent, so the calls do nothing.
const char* logName(void) {
    return "host";
}

void logSetComponent(const char* component) {
    (void)component;
}

void logInitialize(void) {
}

void logLine(const char* format, ...) {
    (void)format;
}

void logClose(void) {
}

#endif

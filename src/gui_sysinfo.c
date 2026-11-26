/* gui_sysinfo.c - what the debug screen's right column says about the machine (GuiOverlayDebug.getDebugInfoRight):
 * vanilla reads the JVM's heap (Runtime.maxMemory / totalMemory / freeMemory) and OpenGlHelper.getCpu (oshi's logical
 * processor count and processor name). A native client has no heap of its own size; the nearest counterparts are the
 * process's resident memory (in use), its committed private memory (allocated) and the machine's physical memory
 * (the most it could have). The processor line is vanilla's: "<logical processors>x <name>", white space collapsed. */
#include "gui.h"
#include "util.h"
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "cpu.h"   /* cpu_name */

/* resident / committed bytes of this process (util_process_memory: the working set and private bytes on Windows,
 * /proc/self/statm on Linux, the process's own kinfo_proc on OpenBSD) and the machine's physical memory; 0 when the
 * system does not say */
void sysinfo_memory(uint64_t *in_use, uint64_t *allocated, uint64_t *physical) {
    int64_t resident, peak, committed;
    util_process_memory(&resident, &peak, &committed);
    *in_use = resident > 0 ? (uint64_t)resident : 0;
    *allocated = committed > 0 ? (uint64_t)committed : 0;
    *physical = 0;
#ifdef _WIN32
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) *physical = ms.ullTotalPhys;
#elif defined(_SC_PHYS_PAGES)
    long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page > 0) *physical = (uint64_t)pages * (uint64_t)page;
#endif
}

static int logical_processors(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int)si.dwNumberOfProcessors;
#elif defined(_SC_NPROCESSORS_ONLN)
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#else
    return 1;
#endif
}

/* OpenGlHelper.getCpu */
const char *sysinfo_cpu(void) {
    static char cpu[160];
    if (cpu[0]) return cpu;
    char name[64];
    /* CPUID's brand string on x86_64; the registry's name on Windows/arm64, hw.model on the BSDs, /proc/cpuinfo on
     * Linux (src/cpu.c, which reads it at start-up, before OpenBSD's sandbox would refuse the sysctl) */
    snprintf(name, sizeof name, "%s", cpu_name());
    if (!name[0]) snprintf(name, sizeof name, "<unknown>");
    char raw[160];
    snprintf(raw, sizeof raw, "%dx %s", logical_processors(), name);
    /* replaceAll("\\s+", " ") */
    size_t o = 0;
    int space = 0;
    for (const char *p = raw; *p && o + 1 < sizeof cpu; p++) {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') { space = 1; continue; }
        if (space && o) cpu[o++] = ' ';
        space = 0;
        cpu[o++] = *p;
    }
    if (space && o + 1 < sizeof cpu) cpu[o++] = ' ';
    cpu[o] = 0;
    return cpu;
}

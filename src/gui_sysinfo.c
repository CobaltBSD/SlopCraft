/* gui_sysinfo.c - what the debug screen's right column says about the machine (GuiOverlayDebug.getDebugInfoRight):
 * vanilla reads the JVM's heap (Runtime.maxMemory / totalMemory / freeMemory) and OpenGlHelper.getCpu (oshi's logical
 * processor count and processor name). A native client has no heap of its own size; the nearest counterparts are the
 * process's resident memory (in use), its committed private memory (allocated) and the machine's physical memory
 * (the most it could have). The processor line is vanilla's: "<logical processors>x <name>", white space collapsed. */
#include "gui.h"
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

/* resident / committed bytes of this process and the machine's physical memory; 0 when the system does not say */
void sysinfo_memory(uint64_t *in_use, uint64_t *allocated, uint64_t *physical) {
    *in_use = *allocated = *physical = 0;
#ifdef _WIN32
    typedef struct {
        DWORD cb, PageFaultCount;
        SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
               QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage;
    } PMCEX;   /* PROCESS_MEMORY_COUNTERS_EX, without psapi.h */
    static BOOL (WINAPI *get_mem)(HANDLE, void *, DWORD);
    static int looked;
    if (!looked) {
        looked = 1;
        HMODULE k = GetModuleHandleA("kernel32.dll");
        if (k) get_mem = (BOOL (WINAPI *)(HANDLE, void *, DWORD))(void (*)(void))GetProcAddress(k, "K32GetProcessMemoryInfo");
    }
    PMCEX pm;
    memset(&pm, 0, sizeof pm);
    pm.cb = sizeof pm;
    if (get_mem && get_mem(GetCurrentProcess(), &pm, sizeof pm)) {
        *in_use = pm.WorkingSetSize;
        *allocated = pm.PrivateUsage;
    }
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) *physical = ms.ullTotalPhys;
#else
    FILE *f = fopen("/proc/self/statm", "r");
    if (f) {
        unsigned long size = 0, resident = 0;
        if (fscanf(f, "%lu %lu", &size, &resident) == 2) {
            long page = sysconf(_SC_PAGESIZE);
            *in_use = (uint64_t)resident * (uint64_t)page;
            *allocated = (uint64_t)size * (uint64_t)page;
        }
        fclose(f);
    }
#ifdef _SC_PHYS_PAGES
    long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page > 0) *physical = (uint64_t)pages * (uint64_t)page;
#endif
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
    char name[64] = "";
#if defined(__x86_64__) || defined(__i386__)
    unsigned int r[12], max_ext = __get_cpuid_max(0x80000000u, NULL);
    if (max_ext >= 0x80000004u) {
        for (unsigned int i = 0; i < 3; i++) __get_cpuid(0x80000002u + i, &r[i * 4], &r[i * 4 + 1], &r[i * 4 + 2], &r[i * 4 + 3]);
        memcpy(name, r, 48);
        name[48] = 0;
    }
#else
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            char *c = strchr(line, ':');
            if (c && (!strncmp(line, "model name", 10) || !strncmp(line, "Processor", 9) || !strncmp(line, "cpu model", 9))) {
                snprintf(name, sizeof name, "%s", c + 1);
                break;
            }
        }
        fclose(f);
    }
#endif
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

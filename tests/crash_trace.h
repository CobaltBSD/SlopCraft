/* crash_trace.h - a test's own crash report on Windows: the faulting thread's stack, symbolised from the build's
 * debug information, printed to stderr when an exception nobody handles ends the process. Include it once, at the end
 * of a test's main file (windows.h's macros then stay out of the test), call crash_trace_install() first thing in
 * main(), and link -ldbghelp. Elsewhere it does nothing. */
#ifndef SLOPCRAFT_CRASH_TRACE_H
#define SLOPCRAFT_CRASH_TRACE_H

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdint.h>

static LONG WINAPI crash_trace_filter(EXCEPTION_POINTERS *ep) {
    HANDLE proc = GetCurrentProcess(), thread = GetCurrentThread();
    fprintf(stderr, "\n*** crash: exception 0x%08lx at %p (thread %lu)\n", (unsigned long)ep->ExceptionRecord->ExceptionCode,
            ep->ExceptionRecord->ExceptionAddress, (unsigned long)GetCurrentThreadId());
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2)
        fprintf(stderr, "*** %s address %p\n", ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
                (void *)ep->ExceptionRecord->ExceptionInformation[1]);
    SymSetOptions(SYMOPT_UNDNAME);
    SymInitialize(proc, NULL, TRUE);
    CONTEXT ctx = *ep->ContextRecord;
    STACKFRAME64 sf;
    memset(&sf, 0, sizeof sf);
    sf.AddrPC.Offset = ctx.Rip;    sf.AddrPC.Mode = AddrModeFlat;
    sf.AddrFrame.Offset = ctx.Rbp; sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Offset = ctx.Rsp; sf.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 40; i++) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &sf, &ctx, NULL, SymFunctionTableAccess64,
                         SymGetModuleBase64, NULL) || !sf.AddrPC.Offset) break;
        DWORD64 base = SymGetModuleBase64(proc, sf.AddrPC.Offset);
        char mod[MAX_PATH] = "?";
        if (base) GetModuleFileNameA((HMODULE)(uintptr_t)base, mod, sizeof mod);
        /* the address as the image's own (base 0x140000000) for llvm-symbolizer over the DWARF of the build */
        fprintf(stderr, "  #%02d 0x%llx  (%s +0x%llx)\n", i, (unsigned long long)(0x140000000ull + (sf.AddrPC.Offset - base)),
                mod, (unsigned long long)(sf.AddrPC.Offset - base));
    }
    fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

void crash_trace_install(void) { SetUnhandledExceptionFilter(crash_trace_filter); }
#else
void crash_trace_install(void) {}
#endif

#endif

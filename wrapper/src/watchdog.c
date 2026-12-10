/* HP3_WATCHDOG=1 (tests): when the game shows no frame for 3 seconds, the main thread's EIP and the return addresses
   found on its stack go to the log, as module+offset. */
#include "port.h"
#include "log.h"
#include <psapi.h>
#include <intrin.h>

static HANDLE g_main;
static volatile LONG g_tick;

void watchdog_frame(void) { InterlockedIncrement(&g_tick); }

static const char *where(DWORD a)
{
    HMODULE m;
    char name[MAX_PATH];
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(UINT_PTR)a, &m))
        return NULL;
    GetModuleBaseNameA(GetCurrentProcess(), m, name, MAX_PATH);
    HMODULE self = NULL;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)where, &self);
    return fmt("%s%s+%lx", m == self ? "port:" : "", name, a - (DWORD)(UINT_PTR)m);
}

/* a return address: in a module, and right after a call instruction */
static BOOL after_call(DWORD a)
{
    MEMORY_BASIC_INFORMATION mi;
    /* code in a module (the unpacked exe's code is not marked executable) */
    if (!VirtualQuery((void *)(UINT_PTR)(a - 7), &mi, sizeof mi) || mi.State != MEM_COMMIT || mi.Type != MEM_IMAGE ||
        (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return FALSE;
    const BYTE *p = (const BYTE *)(UINT_PTR)a;
    return p[-5] == 0xe8 || (p[-2] == 0xff && (p[-1] & 0x38) == 0x10) || (p[-3] == 0xff && (p[-2] & 0x38) == 0x10) ||
           (p[-6] == 0xff && (p[-5] & 0x38) == 0x10) || (p[-7] == 0xff && (p[-6] & 0x38) == 0x10);
}

static DWORD WINAPI run(void *arg)
{
    static DWORD stack[4096];
    LONG last = -1;
    int still = 0;
    for (;;) {
        Sleep(500);
        LONG t = g_tick;
        if (t != last || t == 0) { last = t; still = 0; continue; }
        if ((still += 500) < 3000) continue;
        still = 0;                      /* again in 3 s while it lasts */
        /* while the thread is suspended: nothing that may take a lock it holds (loader, heap, the log) */
        SuspendThread(g_main);
        CONTEXT c = { .ContextFlags = CONTEXT_FULL };
        GetThreadContext(g_main, &c);
        DWORD n = 0;
        for (DWORD *sp = (DWORD *)(UINT_PTR)c.Esp; n < ARRAYSIZE(stack); n += 1024, sp += 1024) {
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery(sp, &mi, sizeof mi) || mi.State != MEM_COMMIT ||
                (BYTE *)mi.BaseAddress + mi.RegionSize < (BYTE *)(sp + 1024))
                break;
            memcpy(stack + n, sp, 4096);
        }
        ResumeThread(g_main);
        log_line("watchdog: no frame for %d s; main thread at %08lx %s", 3, c.Eip, where(c.Eip) ? where(c.Eip) : "");
        for (DWORD i = 0, found = 0; i < n && found < 20; i++) {
            const char *w = stack[i] > 0x10000 && after_call(stack[i]) ? where(stack[i]) : NULL;
            if (w) { log_line("watchdog:   [esp+%04lx] %08lx %s", i * 4, stack[i], w); found++; }
        }
    }
    return 0;
}

/* every exception (the first 20): code, address and the return addresses on the faulting thread's stack */
static LONG CALLBACK veh(EXCEPTION_POINTERS *ep)
{
    static LONG count;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == 0x406d1388 || code == DBG_PRINTEXCEPTION_C || code == 0x4001000a) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&count) > 20) return EXCEPTION_CONTINUE_SEARCH;
    DWORD a = (DWORD)(UINT_PTR)ep->ExceptionRecord->ExceptionAddress;
    const char *w = where(a);
    log_line("exception %08lx at %08lx %s (info %08lx %08lx), eax %08lx ecx %08lx edx %08lx esi %08lx edi %08lx",
             code, a, w ? w : "", (DWORD)ep->ExceptionRecord->ExceptionInformation[0],
             (DWORD)ep->ExceptionRecord->ExceptionInformation[1], ep->ContextRecord->Eax, ep->ContextRecord->Ecx,
             ep->ContextRecord->Edx, ep->ContextRecord->Esi, ep->ContextRecord->Edi);
    DWORD *sp = (DWORD *)(UINT_PTR)ep->ContextRecord->Esp;
    if (a < 0x10000) {                  /* a call to nothing: the caller is on top of the stack */
        const char *c0 = where(sp[0]), *c1 = where(sp[1]);
        log_line("exception:   stack top %08lx %s, %08lx %s, %08lx %08lx", sp[0], c0 ? c0 : "", sp[1], c1 ? c1 : "",
                 sp[2], sp[3]);
    }
    for (int i = 0, found = 0; i < 8192 && found < 48; i++) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery(sp + i, &mi, sizeof mi) || mi.State != MEM_COMMIT) break;
        const char *r = sp[i] > 0x10000 && after_call(sp[i]) ? where(sp[i]) : NULL;
        if (r) { log_line("exception:   [esp+%04x] %08lx %s", i * 4, sp[i], r); found++; }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void watchdog_init(void)
{
    char v[8];
    if (!GetEnvironmentVariableA("HP3_WATCHDOG", v, sizeof v) || v[0] == '0') return;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main, 0, FALSE,
                    DUPLICATE_SAME_ACCESS);
    CloseHandle(CreateThread(NULL, 0, run, NULL, 0, NULL));
    AddVectoredExceptionHandler(1, veh);
    log_line("watchdog on");
}

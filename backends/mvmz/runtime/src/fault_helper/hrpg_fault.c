// Optional crash catcher for the MV/MZ runtime (loaded by vita_main.cpp with
// sceKernelLoadStartModule). It imports kubridge's exception API. Without
// kubridge the Vita refuses to load it (missing library). A kubridge too old
// to have one of the functions still loads it, with that stub left jumping to
// address 0, so module_start checks every stub before calling anything and
// fails to start instead. Either way the runtime just runs without it. Built twice:
//   hrpg_fault.suprx      kuKernelRegisterExceptionHandler (newer kubridge)
//   hrpg_fault_old.suprx  kuKernelRegisterAbortHandler (older kubridge)
// On a data abort (bad read/write) or prefetch abort (jump to a bad code
// address) it calls the runtime's report function on the faulting thread.
// If that returns, or faults again, the handler is released and the fault
// replays into the system's normal crash dump.
#include <psp2/kernel/modulemgr.h>
#include <kubridge.h>
#include "hrpg_fault.h"

#if defined(HRPG_FAULT_FAKE_FUNC)
extern int hrpgFakeKubridgeFunction(void);
#define HRPG_FAKE_FN hrpgFakeKubridgeFunction
#define HRPG_FAKE_CALL() hrpgFakeKubridgeFunction()
#elif defined(HRPG_FAULT_FAKE_LIB)
extern int hrpgFakeLibraryFunction(void);
#define HRPG_FAKE_FN hrpgFakeLibraryFunction
#define HRPG_FAKE_CALL() hrpgFakeLibraryFunction()
#endif

// What the loader leaves in a 16-byte import stub (read back on the test Vita):
//   resolved kernel export  movw r12,#n / svc 0 / bx lr
//   resolved user export    movw r12,#lo / movt r12,#hi / bx r12
//   unresolved              sub r12,pc,#8 / mov pc,#0   (jumps to 0)
// Only the resolved shapes count; anything else is treated as missing.
static int stubResolved(const void *fn) {
    const volatile uint32_t *w = (const volatile uint32_t *)((uintptr_t)fn & ~1u);
    if ((w[0] & 0xfff0f000u) != 0xe300c000u) return 0;   // movw r12, #imm
    if (w[1] == 0xef000000u && w[2] == 0xe12fff1eu) return 1;
    if ((w[1] & 0xfff0f000u) == 0xe340c000u && w[2] == 0xe12fff1cu) return 1;
    return 0;
}

static HrpgFaultCallback g_cb;
static volatile int g_busy;

static void releaseAll(void) {
#ifdef HRPG_FAULT_OLD_API
    kuKernelReleaseAbortHandler();
#else
    kuKernelReleaseExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT);
    kuKernelReleaseExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_PREFETCH_ABORT);
#endif
}

#ifdef HRPG_FAULT_OLD_API
static void onFault(KuKernelAbortContext *c) {
    if (g_busy++ == 0 && g_cb) {
        HrpgFaultInfo info = {c->pc, c->lr, c->sp, c->FAR, c->FSR, c->abortType, 1};
        g_cb(&info);
    }
    releaseAll();
}
#else
static void onFault(KuKernelExceptionContext *c) {
    if (g_busy++ == 0 && g_cb) {
        HrpgFaultInfo info = {c->pc, c->lr, c->sp, c->FAR, c->FSR, c->exceptionType, 2};
        g_cb(&info);
    }
    releaseAll();
}
#endif

int module_start(SceSize args, void *argp) {
    const HrpgFaultArgs *a = (const HrpgFaultArgs *)argp;
    if (!a || args < sizeof(*a) || a->size != sizeof(*a) || !a->onFault)
        return SCE_KERNEL_START_FAILED;
#ifdef HRPG_FAULT_OLD_API
    if (!stubResolved((const void *)kuKernelRegisterAbortHandler) ||
        !stubResolved((const void *)kuKernelReleaseAbortHandler))
        return SCE_KERNEL_START_FAILED;
#else
    if (!stubResolved((const void *)kuKernelRegisterExceptionHandler) ||
        !stubResolved((const void *)kuKernelReleaseExceptionHandler))
        return SCE_KERNEL_START_FAILED;
#endif
    g_cb = a->onFault;
#ifdef HRPG_FAKE_CALL
    // Test builds: a function no kubridge has must be caught by the check.
    if (!stubResolved((const void *)HRPG_FAKE_FN)) return SCE_KERNEL_START_FAILED;
    if (HRPG_FAKE_CALL() != 0x12345) return SCE_KERNEL_START_FAILED;
#endif
#ifdef HRPG_FAULT_OLD_API
    if (kuKernelRegisterAbortHandler(onFault, 0, 0) < 0)
        return SCE_KERNEL_START_FAILED;
#else
    if (kuKernelRegisterExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT, onFault, 0, 0) < 0)
        return SCE_KERNEL_START_FAILED;
    if (kuKernelRegisterExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_PREFETCH_ABORT, onFault, 0, 0) < 0) {
        kuKernelReleaseExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT);
        return SCE_KERNEL_START_FAILED;
    }
#endif
    return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp) {
    (void)args; (void)argp;
    releaseAll();
    return SCE_KERNEL_STOP_SUCCESS;
}

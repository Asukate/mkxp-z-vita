@ Test-only stubs (HRPG_FAULT_FAKE): a kubridge function NID no kubridge
@ exports, and a library that does not exist. The Vita must refuse the
@ module; the runtime must carry on without it.
#ifdef HRPG_FAULT_FAKE_FUNC
    .section .vitalink.fstubs.kubridge,"ax",%progbits
    .align 4
    .global hrpgFakeKubridgeFunction
    .type hrpgFakeKubridgeFunction, %function
hrpgFakeKubridgeFunction:
    .word 0x00010000, 0x6db9389b, 0x48525047, 0xe320f000
#endif
#ifdef HRPG_FAULT_FAKE_LIB
    .section .vitalink.fstubs.HrpgNoSuchLibrary,"ax",%progbits
    .align 4
    .global hrpgFakeLibraryFunction
    .type hrpgFakeLibraryFunction, %function
hrpgFakeLibraryFunction:
    .word 0x00010000, 0x4e4f4c42, 0x48525048, 0xe320f000
#endif

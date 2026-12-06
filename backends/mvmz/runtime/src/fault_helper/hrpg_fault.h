#pragma once
// Shared between the optional hrpg_fault*.suprx helpers and vita_main.cpp.
#include <stdint.h>

typedef struct HrpgFaultInfo {
    uint32_t pc, lr, sp;
    uint32_t far;      // faulting data address (data abort)
    uint32_t fsr;      // fault status; bit 11 set = write
    uint32_t type;     // 0 data abort, 1 prefetch abort
    uint32_t api;      // 2 exception API, 1 old abort API
} HrpgFaultInfo;

typedef void (*HrpgFaultCallback)(const HrpgFaultInfo *info);

typedef struct HrpgFaultArgs {
    uint32_t size;     // sizeof(HrpgFaultArgs)
    HrpgFaultCallback onFault;
} HrpgFaultArgs;

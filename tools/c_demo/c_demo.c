/*
 * CAIRNX C Homebrew Demo (phase 13)
 *
 * A genuinely compiler-built C program: compiled by clang (zig cc,
 * i386-windows PE32), linked by lld-link and packed into an XBE by
 * tools/pe_to_xbe.py. It exercises real compiler-generated code on CAIRNX:
 * stack frames, loops, arrays, structs, a switch, function pointers, calls to
 * xboxkrnl HLE exports through a patched kernel thunk table, an xboxkrnl DATA
 * export (XboxHardwareInfo / XeImageFileName) and a cooperative guest thread
 * created with PsCreateSystemThreadEx and joined with NtWaitForSingleObject.
 *
 * SPDX-License-Identifier: MIT
 */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

/* Kernel thunk table: the XBE loader patches each 0x80000000|ordinal slot in
 * place with the HLE trampoline address. Order must match THUNK_ORDERS in
 * tools/build_c_demo.py. */
enum {
    TH_DbgPrint = 0,   /* 8   DbgPrint (cdecl variadic) */
    TH_HalReturn = 1,  /* 49  HalReturnToFirmware @4 */
    TH_PsCreate = 2,   /* 255 PsCreateSystemThreadEx @40 */
    TH_NtWait = 3,     /* 233 NtWaitForSingleObject @12 */
    TH_HwInfo = 4,     /* 322 XboxHardwareInfo (DATA) */
    TH_ImageName = 5,  /* 326 XeImageFileName (DATA, ANSI_STRING) */
    TH_CurrentThread = 6, /* 104 KeGetCurrentThread @0 */
    TH_Count = 7,
};

static void* const thunks[TH_Count + 1] __attribute__((section(".rdata"), used, aligned(4))) = {
    (void*)0x80000008u, (void*)0x80000031u, (void*)0x800000FFu, (void*)0x800000E9u,
    (void*)0x80000142u, (void*)0x80000146u, (void*)0x80000068u, 0,
};

static void* thunk_at(int index) {
    return *(void* const volatile*)&thunks[index];
}

typedef int (__attribute__((cdecl)) *DbgPrintFn)(const char* fmt, ...);
typedef void (__attribute__((stdcall)) *HalReturnFn)(u32 routine);
typedef u32 (__attribute__((stdcall)) *PsCreateThreadFn)(u32* handleOut, u32 extSize, u32 stackSize,
                                                        u32 tlsSize, u32* tidOut, void* start,
                                                        void* context, u32 suspended, u32 debugger,
                                                        void* systemRoutine);
typedef u32 (__attribute__((stdcall)) *NtWaitFn)(void* handle, u32 alertable, void* timeout);
typedef void* (__attribute__((stdcall)) *GetCurrentThreadFn)(void);

/* Compiler may lower struct copies / array zeroing to these calls. */
void* memset(void* dst, int value, u32 length) {
    u8* p = (u8*)dst;
    while (length--) {
        *p++ = (u8)value;
    }
    return dst;
}

void* memcpy(void* dst, const void* src, u32 length) {
    u8* d = (u8*)dst;
    const u8* s = (const u8*)src;
    while (length--) {
        *d++ = *s++;
    }
    return dst;
}

typedef struct {
    u32 magic;
    u16 samples[8];
    u32 total;
} WorkState;

static u32 mix_switch(u32 mode, u32 value) {
    switch (mode & 3u) {
        case 0: return value + 0x1111u;
        case 1: return value ^ 0x5A5Au;
        case 2: return value * 3u + 7u;
        default: return value - 0x100u;
    }
}

static u32 (*const ops[4])(u32, u32) = {mix_switch, mix_switch, mix_switch, mix_switch};

static u32 run_checksum(const u16* data, u32 count) {
    u32 acc = 0;
    for (u32 i = 0; i < count; ++i) {
        acc = (acc << 3) ^ (acc >> 29) ^ data[i];
        acc = ops[i & 3u](i, acc);
    }
    return acc;
}

static u32 __attribute__((stdcall)) worker_main(void* argument) {
    WorkState* state = (WorkState*)argument;
    DbgPrintFn dbg = (DbgPrintFn)thunk_at(TH_DbgPrint);
    GetCurrentThreadFn getThread = (GetCurrentThreadFn)thunk_at(TH_CurrentThread);

    u16 scratch[8];
    for (u32 i = 0; i < 8; ++i) {
        scratch[i] = (u16)(state->samples[i] * 3u + i);
    }
    const u32 workerSum = run_checksum(scratch, 8);
    state->total = workerSum;
    state->magic = 0x574F524Bu; /* "WORK" */
    dbg("C demo worker: kthread=%08X sum=%u\n", (u32)getThread(), workerSum);
    return 0;
}

static char* append_text(char* out, const char* text) {
    while (*text) {
        *out++ = *text++;
    }
    return out;
}

void __attribute__((cdecl)) _start(void) {
    DbgPrintFn dbg = (DbgPrintFn)thunk_at(TH_DbgPrint);
    HalReturnFn halt = (HalReturnFn)thunk_at(TH_HalReturn);
    PsCreateThreadFn createThread = (PsCreateThreadFn)thunk_at(TH_PsCreate);
    NtWaitFn ntWait = (NtWaitFn)thunk_at(TH_NtWait);

    /* xboxkrnl DATA exports: slot holds the address of the export value. */
    const u8* hw = (const u8*)thunk_at(TH_HwInfo);
    const u16* imageDesc = (const u16*)thunk_at(TH_ImageName);
    const char* imageName = (const char*)(*(const u32*)((const u8*)imageDesc + 4));

    WorkState state;
    memset(&state, 0, sizeof(state));
    state.magic = 0x43414952u; /* "CAIR" */
    for (u32 i = 0; i < 8; ++i) {
        state.samples[i] = (u16)(i * i + 5u);
    }
    const u32 mainSum = run_checksum(state.samples, 8);

    /* XboxHardwareInfo: Flags(4), GpuRevision(1)=0xA1, McpRevision(1)=0xB1. */
    u32 flags = 0;
    memcpy(&flags, hw, 4);
    dbg("C demo: compiler=clang mainSum=%u flags=%u gpu=%02X mcp=%02X imageLen=%u\n", mainSum, flags,
        (u32)hw[4], (u32)hw[5], (u32)imageDesc[0]);

    char pathBuffer[64];
    memset(pathBuffer, 0, sizeof(pathBuffer));
    u32 pathLen = (u32)imageDesc[0];
    if (pathLen > 63u) {
        pathLen = 63u;
    }
    memcpy(pathBuffer, imageName, pathLen);
    pathBuffer[pathLen] = 0;
    dbg("C demo: image=%s\n", pathBuffer);

    u32 handle = 0;
    u32 tid = 0;
    const u32 status = createThread(&handle, 0u, 0x4000u, 0u, &tid, (void*)worker_main, &state, 0u,
                                    0u, 0);
    dbg("C demo: createThread status=%u handle=%08X tid=%u\n", status, handle, tid);
    const u32 waitStatus = ntWait((void*)handle, 0u, 0);
    dbg("C demo: wait status=%u workerMagic=%08X workerSum=%u\n", waitStatus, state.magic,
        state.total);

    char summary[64];
    char* w = append_text(summary, "C demo: done ");
    if (state.magic == 0x574F524Bu && mainSum != state.total) {
        w = append_text(w, "OK");
    } else {
        w = append_text(w, "FAIL");
    }
    *w = 0;
    dbg("%s\n", summary);

    halt(0);
    for (;;) {
    }
}

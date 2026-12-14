// crash_report_nx.c - the Switch's crash report (switch/CMakeLists.cmake builds it in place of src/crash_report.c,
// whose sigaction / sigaltstack newlib on the Switch lacks). libnx's exception hook (__libnx_exception_handler)
// writes the same ct_crash.txt as the desktop's, in the data folder (src/nx.c made it the working folder):
// the frame, location and mode the game was in, the fault, the registers with the program counter as an offset
// into the program (for `aarch64-none-elf-addr2line -e Belthasar.elf 0x...`), a frame-pointer walk of the stack,
// and the snapshot the host's saver writes (ct_crash.state). Returning hands the fault to libnx's svcBreak, so
// Atmosphere still writes its own report (sdmc:/atmosphere/crash_reports/).
#include "crash_report.h"
#include "data_revision.h"
#include <switch.h>
#include <stdalign.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define CRASH_TXT   "ct_crash.txt"
#define CRASH_STATE "ct_crash.state"

static volatile int g_frame = -1, g_loc = -1;
static const char* volatile g_mode = "start";
static CtCrashSaver g_saver;
static void* g_saverCtx;
static volatile int g_inHandler;

// libnx's default exception stack is 1 KB: too little for stdio (libnx's runtime/init.c, the weak defaults).
alignas(16) u8 __nx_exception_stack[0x10000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

void CtCrashInstall(void) {}   // defining __libnx_exception_handler is what turns libnx's hook on
void CtCrashSetContext(int frame, int loc, const char* mode) { g_frame = frame; g_loc = loc; g_mode = mode; }
void CtCrashSetSaver(CtCrashSaver fn, void* ctx) { g_saver = fn; g_saverCtx = ctx; }

static FILE* g_f;
static void say(const char* fmt, ...) {
  va_list ap;
  if (g_f) { va_start(ap, fmt); vfprintf(g_f, fmt, ap); va_end(ap); }
  va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);   // and latest.log
}

static const char* descName(u32 d) {
  switch (d) {
    case ThreadExceptionDesc_InstructionAbort: return "instruction abort";
    case ThreadExceptionDesc_MisalignedPC:     return "misaligned PC";
    case ThreadExceptionDesc_MisalignedSP:     return "misaligned SP";
    case ThreadExceptionDesc_SError:           return "SError";
    case ThreadExceptionDesc_BadSVC:           return "bad SVC";
    case ThreadExceptionDesc_Trap:             return "trap";
    case ThreadExceptionDesc_Other:            return "data abort or other";
    default:                                   return "unknown";
  }
}

static int query(u64 addr, MemoryInfo* mi) {
  u32 pi;
  return R_SUCCEEDED(svcQueryMemory(mi, &pi, addr));
}

// The start of the executable region holding `addr` (the program's code), or 0.
static u64 codeBase(u64 addr) {
  MemoryInfo mi;
  if (!query(addr, &mi) || !(mi.perm & Perm_X)) return 0;
  return mi.addr;
}

static int readable(u64 addr, u64 len) {
  MemoryInfo mi;
  if (addr & 7) return 0;
  if (!query(addr, &mi) || !(mi.perm & Perm_R)) return 0;
  return addr + len <= mi.addr + mi.size;
}

void __libnx_exception_handler(ThreadExceptionDump* ctx) {
  if (g_inHandler++) return;             // a fault inside the report: the first one stands
  g_f = fopen(CRASH_TXT, "a");
  char ts[32] = "?";
  time_t t = time(NULL);
  struct tm* lt = localtime(&t);
  if (lt) strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", lt);
  say("\n=== Belthasar crash, %s ===\n", ts);
  say("executable: Belthasar.nro (Nintendo Switch)\n");
  say("data revision this build expects: %016llX\n", (unsigned long long)CT_DATA_REVISION);
  say("fault: %s (0x%X), address %016llX\n", descName(ctx->error_desc), (unsigned)ctx->error_desc,
      (unsigned long long)ctx->far.x);
  say("frame %d, location %03X, mode %s\n", g_frame, g_loc & 0xFFF, g_mode ? g_mode : "?");

  u64 pc = ctx->pc.x, base = codeBase(pc);
  say("pc %016llX (Belthasar.elf + 0x%llX)  lr %016llX  sp %016llX\n", (unsigned long long)pc,
      (unsigned long long)(base ? pc - base : 0), (unsigned long long)ctx->lr.x, (unsigned long long)ctx->sp.x);
  for (int i = 0; i < 29; i++)
    say("x%-2d %016llX%s", i, (unsigned long long)ctx->cpu_gprs[i].x, (i % 4 == 3 || i == 28) ? "\n" : "  ");

  // The call chain through the frame pointers: each frame holds the caller's frame pointer and its return address.
  say("stack (offsets into Belthasar.elf):\n");
  if (base) say("  0x%llX\n", (unsigned long long)(pc - base));
  if (base && codeBase(ctx->lr.x) == base) say("  0x%llX (lr)\n", (unsigned long long)(ctx->lr.x - base));
  u64 fp = ctx->fp.x;
  for (int depth = 0; depth < 32 && base && fp && readable(fp, 16); depth++) {
    u64 next = ((const u64*)(uintptr_t)fp)[0], ret = ((const u64*)(uintptr_t)fp)[1];
    if (!ret || codeBase(ret) != base) break;
    say("  0x%llX\n", (unsigned long long)(ret - base));
    if (next <= fp) break;
    fp = next;
  }

  if (g_saver) {
    say("snapshot: writing %s ...\n", CRASH_STATE);
    int ok = g_saver(g_saverCtx, CRASH_STATE);
    say("snapshot: %s\n", ok ? "written" : "failed");
  }
  say("Please attach this file (%s) to your report; keep %s for when you are asked for it.\n", CRASH_TXT, CRASH_STATE);
  if (g_f) { fclose(g_f); g_f = NULL; }
  fflush(stderr);
}

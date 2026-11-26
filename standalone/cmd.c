/* Commands from the host, as ps2link takes them: ps2link.irx on the IOP
   gets ps2client's UDP packets and sends each by SIF DMA to EE address
   0xFF800 (CMD_AREA): word 0 the PKO_RPC_* number (not 0, so it tells a
   new packet), the network packet from word 1 (fields big-endian). The
   SIF0 DMA end interrupt copies it and wakes the command thread.

   The commands both sides of mxlink serve alike are ../common/pko.c's;
   execee, reset and the IOP's exception are served here. */

#include <mx/bios.h>
#include <mx/cpu.h>
#include <mx/debug.h>
#include <mx/hw/formats.h>
#include <mx/hw/regs.h>
#include <mx/sif.h>
#include <mx/string.h>

#include <stdarg.h>

#include "../common/pko.h"
#include "mxlink.h"

#define CMD_AREA 0x000FF800u

/* libmx's (src/base/sifdma.c): SIF0 started again for the next packet */
void mx__sif_dchain(int intr);

static int cmd_tid;
static int sif0_id;
/* the packet, copied out of CMD_AREA by the interrupt */
static u8 pkt[1024] __attribute__((aligned(16)));
static volatile int pkt_new;
/* mx_loader_launch: as an EXECEE, in the command thread */
static volatile int launch_argc;
static const char *launch_args;
static u32 launch_len;

static int sif0_handler(int ch, void *arg, void *addr) {
  (void)ch, (void)arg, (void)addr;
  volatile u32 *a = MX_UNCACHED((u32 *)(uintptr_t)CMD_AREA);
  if (a[0]) {
    u32 *d = (u32 *)pkt;
    for (u32 i = 0; i < sizeof pkt / 4; i++)
      d[i] = a[i];
    a[0] = 0;
    mx_sync();
    pkt_new = 1;
    mx_bios_iwakeup_thread(cmd_tid);
    /* the next packet only after a command of ours: libmx's handler of
       SIF0 (its RPC answers) skips a packet while the channel runs, so a
       start here for its packet would lose it; it starts it itself then */
    mx__sif_dchain(1);
  }
  return 0;
}

/* ---- the side's functions of ../common/pko.c ---------------------------- */

void pko_log(int bad, const char *fmt, ...) {
  char line[CON_COLS + 1];
  va_list ap;
  va_start(ap, fmt);
  mx_vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  con_log(bad ? CON_RED : CON_WHITE, "%s", line);
}

/* the commands that use the IOP's file server: not while a program runs
   (it has the SIF replies) */
int pko_files_free(const char *what) {
  if (!exec_running())
    return 0;
  con_log(CON_RED, "%s: not while a program runs", what);
  return -1;
}

/* all of the EE's memory, at its own addresses (the BIOS's TLB maps it 1:1) */
int pko_mem_read(u32 phys, void *to, u32 n) {
  if (phys >= 0x02000000u || n > 0x02000000u - phys)
    return -1;
  memcpy(to, (const void *)(uintptr_t)phys, n);
  return 0;
}

int pko_mem_write(u32 phys, const void *from, u32 n) {
  if (phys >= 0x02000000u || n > 0x02000000u - phys)
    return -1;
  memcpy((void *)(uintptr_t)phys, from, n);
  return 0;
}

void pko_mem_written(void) {
  mx_bios_flush_cache(0);
  mx_bios_flush_cache(2);
}

/* ---- execee, reset, the IOP's exception --------------------------------- */

static const char *const iop_codes[16] = {
    "interrupt", "TLB modified", "TLB load", "TLB store", "address load", "address store",
    "bus fetch", "bus data",  "syscall",      "break",    "reserved instr", "coprocessor",
    "overflow",  "trap",      "?",            "?"};

/* the IOP's exception (ps2link.irx's packet: epc, cause, badvaddr, status,
   32 registers, ..., the module's relative EPC (word 40), the name length,
   the name) */
static void iop_exception(const u32 *w) {
  exec_kill();
  u32 epc = w[1], cause = w[2], bad = w[3], sr = w[4];
  const u32 *regs = &w[5];
  char name[64];
  memcpy(name, &w[42], sizeof name - 1);
  name[sizeof name - 1] = 0;
  con_log(CON_RED, "IOP exception: %s", iop_codes[(cause >> 2) & 15]);
  con_log(CON_RED, "  module %s, relative EPC %08x", name, w[40]);
  con_log(CON_RED, "  EPC %08x cause %08x bad %08x sr %08x", epc, cause, bad, sr);
  con_log(CON_RED, "  ra %08x sp %08x", regs[31], regs[29]);
  mx_printf("@@PS2TEST_END@@ status=134\n");
}

static void execee(const u8 *p, u32 len) {
  int argc;
  const char *args;
  u32 n;
  if (pko_execee_args(p, len, &argc, &args, &n) < 0)
    return;
  if (exec_elf(argc, args, n) < 0)
    /* the run's end: a program that cannot start ends it as one that could
       not be found would (127) */
    mx_printf("@@PS2TEST_END@@ status=127\n");
}

static void cmd_thread(void *arg) {
  (void)arg;
  for (;;) {
    while (!pkt_new && !launch_argc)
      mx_bios_sleep_thread();
    if (launch_argc) {
      int argc = launch_argc;
      launch_argc = 0;
      if (exec_elf(argc, launch_args, launch_len) < 0) {
#ifdef MXLINK_EMU
        exec_started(launch_args);
        mxlink_return(127); /* the test's next program (main.c, emu_next) */
#endif
        status_state(ST_READY, 0);
      }
      continue;
    }
    pkt_new = 0;
    const u8 *p = pkt + 4;
    u32 len = sizeof pkt - 4, cmd = pko_be32(p);
    switch (cmd) {
    case PKO_RESET_CMD:
      con_log(CON_YELLOW, "reset");
      mxlink_restart();
      break;
    case PKO_EXECEE_CMD:
      execee(p, len);
      break;
    case PKO_SCRDUMP_CMD:
    case PKO_NETDUMP_CMD:
      break; /* where exceptions are reported: the screen and the host, both */
    case PKO_IOPEXCEP_CMD:
      iop_exception((const u32 *)p);
      break;
    default:
      if (!pko_serve(p, len))
        con_log(CON_RED, "unknown command %08x", cmd);
      break;
    }
  }
}

static u8 cmd_stack[16 * 1024] __attribute__((aligned(16)));

void cmd_launch(int argc, const char *args, u32 args_len) {
  launch_args = args;
  launch_len = args_len;
  launch_argc = argc;
  mx_bios_wakeup_thread(cmd_tid);
}

int cmd_init(void) {
  /* ps2link's command thread: above the programs (64) */
  extern char _gp[];
  struct {
    int status;
    void *func, *stack;
    int stack_size;
    void *gp;
    int initial_priority, current_priority;
    u32 attr, option;
  } tp = {0, (void *)cmd_thread, cmd_stack, sizeof cmd_stack, _gp, 20, 0, 0, 0};
  cmd_tid = mx_bios_create_thread(&tp);
  if (cmd_tid < 0 || mx_bios_start_thread(cmd_tid, 0) < 0)
    return -1;

  MX_UNCACHED((u32 *)(uintptr_t)CMD_AREA)[0] = 0;
  if (MX_R32(MX_D_STAT) & (1u << MX_DMAC_SIF0))
    MX_R32(MX_D_STAT) = 1u << MX_DMAC_SIF0;
  if (!(MX_R32(MX_DMA_SIF0_CHCR) & 0x100))
    mx__sif_dchain(0);
  sif0_id = mx_bios_add_dmac_handler(MX_DMAC_SIF0, sif0_handler, 0, 0);
  mx_bios_enable_dmac(MX_DMAC_SIF0);
  return sif0_id < 0 ? -1 : 0;
}

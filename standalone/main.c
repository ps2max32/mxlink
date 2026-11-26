/* mxlink standalone: the host link as a loader on the BIOS, as ps2link is,
   for the programs mx OS's kernel does not run (standalone ELFs on libmx,
   ps2sdk's, loaders), and MXOS programs through the kernel (exec.c).

   Its start: the network configuration, the IOP reset and the IOP modules
   (the network, the host: file system, the tty), then the command thread;
   the status screen meanwhile.

   As ps2link, it starts twice: the first time (booted by mxboot, a loader
   or PCSX2) it reads the configuration with the IOP as the loader left it,
   keeps it in .data (not cleared at a start) and starts itself again by
   ExecPS2, which resets the EE kernel: the loader's threads and interrupt
   handlers are gone. A reset command from the host (mxlink_restart) and a
   program's return do the same ExecPS2. */

#include <mx/bios.h>
#include <mx/cpu.h>
#include <mx/debug.h>
#include <mx/gs.h>
#include <mx/hw/formats.h>
#include <mx/hw/regs.h>
#include <mx/iop.h>
#include <mx/sif.h>
#include <mx/string.h>
#include <mx/thread.h>
#include <mx/timer.h>

#include "mxlink.h"

/* kept across ExecPS2 (.data is not cleared, .bss is): the configuration
   for mxnet ("ip\0mask\0gw\0") and where it came from, the directory of
   the modules, and the path mxlink was booted from */
#define CONF_MAX 64
static char if_conf[CONF_MAX] __attribute__((section(".data")));
static u32 if_conf_len __attribute__((section(".data"))) = 0;
static const char *conf_from __attribute__((section(".data"))) = "";
static char boot_path[256] __attribute__((section(".data")));
static char module_dir[64] __attribute__((section(".data")));
static u32 restarts __attribute__((section(".data"))) = 0;
/* the program's return (mxlink_return): its path and exit status, and the
   IOP's highest module id after mxlink's modules (a higher one after the
   program: it loaded modules, the IOP is reset) */
static char last_path[256] __attribute__((section(".data")));
static u32 returned __attribute__((section(".data"))) = 0;
static s32 last_status __attribute__((section(".data"))) = 0;
static s32 iop_last __attribute__((section(".data"))) = 0;
static u32 returns __attribute__((section(".data"))) = 0; /* programs returned so far */
/* mx_loader_launch: the program to start after the restart */
static s32 launch_argc __attribute__((section(".data"))) = 0;
static u32 launch_len __attribute__((section(".data"))) = 0;
static char launch_args[256] __attribute__((section(".data"))) = {0};
static char launch_swap[64] __attribute__((section(".data"))) = {0};

#define DEFAULT_IP "192.168.1.10"
#define DEFAULT_NETMASK "255.255.255.0"
#define DEFAULT_GW "192.168.1.0"

/* The IOP modules are files next to mxlink's ELF (make: $(OUT)/MXLINK, a
   folder of its own), else in MODULE_DIR (the kernel's, mc0:/MXOS/, which
   has the same modules), in the order they load. They are read to the
   programs' memory above mxlink's, free whenever the IOP is set up. */
#ifndef MODULE_DIR
#define MODULE_DIR "mc0:/MXOS/"
#endif
/* the kernel's directory: its settings (net.*) and IPCONFIG.DAT */
#define KERNEL_DIR "mc0:/MXOS/"
#define MODULE_MEM ((u8 *)0x01000000)
enum { M_CHIME, M_MXNET = 4 };
static const char *const module_names[] = {
    "chime", "poweroff",
    /* the network: maxsdk's drivers and stack, and mxfast, the fast path
       for host: files and the console (the tty) */
    "mxdev9", "mxeth", "mxnet", "mxfast",
    "ioptrap", "ps2link", "sio2man", "mxmc", "mcserv", "padman",
};
/* chime.irx (the kernel's: the SPU2's voices off at an IOP reset) may be
   missing: a program's sound may then go on after its end */
#define OPTIONAL(i) ((i) == M_CHIME)
#define NMODULES (sizeof module_names / sizeof module_names[0])
static struct {
  const u8 *start;
  u32 size;
} modules[NMODULES];

/* the screen's rows */
#define ROW_TITLE 0
#define ROW_NET 2
#define ROW_HOST 3
#define ROW_MEM 4
#define ROW_STATE 6
#define ROW_LAST 7
#define ROW_HELP 9

static int state = ST_BOOT;
static int chime; /* iop/chime.c's start result, 0: it did not run */

int status_get(void) { return state; }

/* the IOP's status record (iop/cmdHandler.c), which answers ps2client's
   status: over its RPC server, so not while a program runs (it has the SIF
   replies): set before it starts and when mxlink is ready again */
#define NPM_SID 0x014d704eu
#define NPM_STATUS 2
static struct {
  u32 state, returns;
  s32 last_status;
  char path[256];
  u32 pad; /* a multiple of 16 bytes */
} iop_status MX_DMA_LINES;

static void iop_status_send(u32 st) {
  static struct mx_sif_client npm;
  static u32 answer[4] MX_DMA_LINES;
  if (!mx_sif_bound(&npm) && mx_sif_bind_tries(&npm, NPM_SID, 3) < 0)
    return;
  /* first which side this is (an IOP reset may have lost it) */
  pko_link_send(PKO_LINK_STANDALONE, 0);
  iop_status.state = st;
  iop_status.returns = returns;
  iop_status.last_status = last_status;
  memcpy(iop_status.path, last_path, sizeof iop_status.path);
  mx_sif_call(&npm, NPM_STATUS, &iop_status, sizeof iop_status, (void *)MX_UNCACHED(answer), 0);
}

void status_state(int st, const char *what) {
  state = st;
  if (st == ST_READY)
    iop_status_send(1);
  else if (st == ST_RUNNING)
    iop_status_send(2);
  switch (st) {
  case ST_BOOT:
    con_line(ROW_STATE, CON_YELLOW, "State:  starting - %s", what);
    break;
  case ST_READY:
    con_line(ROW_STATE, CON_GREEN, "State:  ready");
    break;
  case ST_RUNNING:
    con_line(ROW_STATE, CON_CYAN, "State:  running %s", what);
    break;
  }
}

/* ---- the network's configuration --------------------------------------- */

static void conf_add(const char *w, u32 len) {
  if (len > 15 || if_conf_len + len + 1 > CONF_MAX)
    return;
  memcpy(if_conf + if_conf_len, w, len);
  if_conf[if_conf_len + len] = 0;
  if_conf_len += len + 1;
}

/* "ip mask gw" (spaces, CR, LF between) into if_conf: 1 when all three */
static int parse_conf(const char *s) {
  u32 n = 0;
  if_conf_len = 0;
  while (*s && n < 3) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
      s++;
    if (!*s)
      break;
    const char *w = s;
    while (*s && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n')
      s++;
    conf_add(w, (u32)(s - w));
    n++;
  }
  return n == 3 && if_conf_len;
}

/* a whole small file, with a 0 after it: its length, -1 */
static int read_small(const char *path, char *buf, u32 room) {
  int fd = mx_fio_open(path, MX_FIO_RDONLY);
  if (fd < 0)
    return -1;
  int n = mx_fio_read(fd, buf, room - 1);
  mx_fio_close(fd);
  buf[n > 0 ? n : 0] = 0;
  return n;
}

/* The kernel's settings (apps/mxos ee/settings.c): "MXOS settings 1",
   "seq=N", "key=value" lines, "end"; of SETTINGS.DAT and SETTINGS.NEW the
   complete one with the higher seq. net.ip, net.mask and net.gw: 1 when
   all three are there. */
static int settings_conf(void) {
  static char buf[4096];
  static const char *const files[2] = {KERNEL_DIR "SETTINGS.DAT", KERNEL_DIR "SETTINGS.NEW"};
  static const char *const keys[3] = {"net.ip=", "net.mask=", "net.gw="};
  char best[3][16] = {{0}};
  u32 best_seq = 0;
  int found = 0;
  for (int f = 0; f < 2; f++) {
    if (read_small(files[f], buf, sizeof buf) <= 0 || strncmp(buf, "MXOS settings 1", 15))
      continue;
    char v[3][16] = {{0}};
    u32 seq = 0;
    int end = 0;
    for (char *l = buf; *l && !end;) {
      char *e = l;
      while (*e && *e != '\n')
        e++;
      char c = *e;
      *e = 0;
      if (e > l && e[-1] == '\r')
        e[-1] = 0;
      if (!strncmp(l, "seq=", 4))
        for (const char *d = l + 4; *d >= '0' && *d <= '9'; d++)
          seq = seq * 10 + (u32)(*d - '0');
      else if (!strcmp(l, "end"))
        end = 1;
      for (int k = 0; k < 3; k++) {
        u32 kl = strlen(keys[k]);
        if (!strncmp(l, keys[k], kl) && strlen(l + kl) < sizeof v[k])
          strcpy(v[k], l + kl);
      }
      l = c ? e + 1 : e;
    }
    if (!end || (found && seq <= best_seq))
      continue;
    memcpy(best, v, sizeof best);
    best_seq = seq;
    found = 1;
  }
  if (!found || !best[0][0] || !best[1][0] || !best[2][0])
    return 0;
  if_conf_len = 0;
  for (int k = 0; k < 3; k++)
    conf_add(best[k], strlen(best[k]));
  return 1;
}

/* the directory of a path, with its last '/' or ':' ("" none) */
static u32 dir_of(const char *path) {
  u32 dir = 0;
  for (u32 i = 0; path[i]; i++)
    if (path[i] == '/' || path[i] == '\\' || path[i] == ':')
      dir = i + 1;
  return dir;
}

static void conf_defaults(void) {
  if_conf_len = 0;
  conf_add(DEFAULT_IP, strlen(DEFAULT_IP));
  conf_add(DEFAULT_NETMASK, strlen(DEFAULT_NETMASK));
  conf_add(DEFAULT_GW, strlen(DEFAULT_GW));
  conf_from = "the defaults";
}

/* The address: IPCONFIG.DAT next to the ELF (as ps2link), the kernel's
   settings, the kernel's IPCONFIG.DAT, else the defaults. */
static void read_conf(void) {
  char path[300], buf[CONF_MAX];
  u32 dir = dir_of(boot_path);
  memcpy(path, boot_path, dir);
  strcpy(path + dir, "IPCONFIG.DAT");
  if (dir && strncmp(boot_path, "host", 4) && read_small(path, buf, sizeof buf) > 0 &&
      parse_conf(buf)) {
    conf_from = "IPCONFIG.DAT here";
    return;
  }
  if (settings_conf()) {
    conf_from = "the kernel's settings";
    return;
  }
  if (read_small(KERNEL_DIR "IPCONFIG.DAT", buf, sizeof buf) > 0 && parse_conf(buf)) {
    conf_from = "the kernel's IPCONFIG.DAT";
    return;
  }
  conf_defaults();
}

/* ---- restarts ----------------------------------------------------------- */

static void restart(void) __attribute__((noreturn));
static void restart(void) {
  extern char __start[], _gp[];
  char *argv[1] = {boot_path};
  restarts++;
  mx_debug_flush();
  mx_bios_flush_cache(0);
  /* ExecPS2 drops the handlers but leaves the channel on: a command from the
     host now would end in the kernel's "DMAC(5) Handler does not exist" and
     its break. cmd_init turns it on again. */
  mx_bios_disable_dmac(MX_DMAC_SIF0);
  mx_bios_exec_ps2(__start, _gp, 1, argv);
  for (;;)
    ;
}

void mxlink_restart(void) {
  exec_kill();
  iop_last = 0; /* ps2link.irx gave up host: for this reset: never kept */
  restart();
}

u32 exec_returns(void) { return returns; }
s32 exec_last_status(void) { return last_status; }

void exec_started(const char *path) {
  u32 n = strlen(path);
  if (n >= sizeof last_path)
    n = sizeof last_path - 1;
  memcpy(last_path, path, n);
  last_path[n] = 0;
}

/* A program's way back (<mx/loader.h>: maxsdk's mx_exit calls it; the
   BIOS's Exit through hook.S): runs in the program, so only this file's
   .data and a BIOS call. The restart's ExecPS2 drops the program's threads,
   semaphores and handlers. */
void mxlink_return(int status) {
  returned = 1;
  returns++;
  last_status = status;
  restart();
}

int mxlink_launch(int argc, const char *args, u32 args_len, const char *swap) {
  u32 n = swap ? strlen(swap) : 0;
  if (n >= sizeof launch_swap)
    n = 0;
  memcpy(launch_swap, swap ? swap : "", n);
  launch_swap[n] = 0;
  if (args_len > sizeof launch_args)
    args_len = sizeof launch_args;
  memcpy(launch_args, args, args_len);
  launch_len = args_len;
  launch_argc = argc;
  restart();
}

/* ---- the IOP ------------------------------------------------------------- */

static int module_open(u32 i) {
  char path[96];
  mx_snprintf(path, sizeof path, "%s%s.irx", module_dir, module_names[i]);
  return mx_fio_open(path, MX_FIO_RDONLY);
}

/* Can the card be read now? The first access takes the card a while. */
static int modules_there(void) {
  for (int i = 0; i < 20; i++) {
    int fd = module_open(M_MXNET);
    if (fd >= 0) {
      mx_fio_close(fd);
      return 1;
    }
    mx_sleep_us(100000);
  }
  return 0;
}

static int read_all(void) {
  u8 *to = MODULE_MEM;
  for (u32 i = 0; i < NMODULES; i++) {
    int fd = module_open(i), size = fd < 0 ? -1 : mx_fio_lseek(fd, 0, MX_FIO_SEEK_END);
    if (OPTIONAL(i) && fd < 0) {
      modules[i].size = 0;
      continue;
    }
    if (size <= 0 || mx_fio_lseek(fd, 0, MX_FIO_SEEK_SET) != 0 ||
        mx_fio_read(fd, to, (u32)size) != size) {
      con_log(CON_RED, "IOP module %s%s.irx: cannot read it", module_dir, module_names[i]);
      if (fd >= 0)
        mx_fio_close(fd);
      return -1;
    }
    mx_fio_close(fd);
    modules[i].start = to;
    modules[i].size = (u32)size;
    to += ((u32)size + 63) & ~63u;
  }
  return 0;
}

/* All modules to memory: with the IOP as it is if that reads them (the
   boot loader's, mxlink's), else after a reset with the ROM's drivers. */
static int read_modules(void) {
  status_state(ST_BOOT, "IOP modules: reading");
  if (mx_sif_init() >= 0 && modules_there() && read_all() == 0)
    return 0;
  if (mx_iop_reset("") < 0 || mx_iop_load_module("rom0:SIO2MAN") < 0 ||
      mx_iop_load_module("rom0:MCMAN") < 0 || mx_iop_load_module("rom0:MCSERV") < 0 ||
      !modules_there()) {
    con_log(CON_RED, "no IOP modules: cannot read %s", module_dir);
    return -1;
  }
  return read_all();
}

static int load(u32 i, const char *args, u32 args_len) {
  int res = 0;
  int id = mx_iop_load_module_buffer(modules[i].start, modules[i].size, args, args_len, &res);
  if (id < 0 || (res & 3) == 1 /* NO_RESIDENT_END: it did not stay */) {
    con_log(CON_RED, "IOP module %s: %d (%d)", module_names[i], id, res);
    return -1;
  }
  return 0;
}

/* After a program: the IOP as mxlink left it (ps2link.irx there, no module
   loaded since)? Then it stays, and the network with it: no reset. */
static int iop_kept(void) {
  if (!returned || !iop_last || mx_sif_init() < 0)
    return 0;
  struct mx_iop_module m;
  return mx_iop_last_module() == iop_last && mx_iop_find_module("ps2link", &m) > 0;
}

/* What a program leaves on the IOP when it ends, so the next finds the IOP as
   it was. A program that crashed or was stopped did none of this itself. */
#define PAD_SID 0x8000010Fu
#define PAD_CLOSE 0x8000010D
static struct mx_sif_client pad_rpc;
static s32 rpc_cmd[32] MX_DMA_LINES, rpc_res[32] MX_DMA_LINES;

static void iop_cleanup(void) {
  /* descriptors 0-2 are the tty's */
  for (int fd = 3; fd < 32; fd++)
    mx_fio_close(fd);
  /* an open port goes on writing the pad's state to EE memory */
  if (mx_sif_bind_tries(&pad_rpc, PAD_SID, 2) == 0 && pad_rpc.server) {
    for (int port = 0; port < 2; port++) {
      volatile s32 *c = MX_UNCACHED(rpc_cmd);
      c[0] = PAD_CLOSE;
      c[1] = port;
      c[2] = 0;
      c[3] = 1;
      mx_sif_call(&pad_rpc, 1, (void *)c, sizeof rpc_cmd, (void *)MX_UNCACHED(rpc_res),
                  sizeof rpc_res);
    }
  }
}

static int boot_iop(void) {
#ifdef MXLINK_EMU
  /* PCSX2 (make EMU=1): the IOP reset with the ROM's modules, no network,
     no ps2link (host: is PCSX2's) */
  if (mx_iop_reset("") < 0 || mx_sif_init() < 0)
    return -1;
  iop_last = mx_iop_last_module();
  return 0;
#endif
  /* what the program loaded is there for the next one, and from now on */
  if (launch_argc) {
    if (mx_sif_init() < 0)
      return -1;
    iop_last = mx_iop_last_module();
    return 0;
  }
  if (iop_kept()) {
    iop_cleanup();
    return 0;
  }
  if (returned)
    con_log(CON_GREY, "the program changed the IOP: reset");
  if (read_modules() < 0)
    return -1;
  status_state(ST_BOOT, "IOP reset");
  if (mx_iop_reset("") < 0) {
    con_log(CON_RED, "the IOP did not come back from its reset");
    return -1;
  }
  mx_iop_patch_lmb();
  mx_iop_patch_prefix_check();
  chime = 0;
  if (modules[M_CHIME].size &&
      (mx_iop_load_module_buffer(modules[M_CHIME].start, modules[M_CHIME].size, 0, 0, &chime) < 0 ||
       (chime & 3) != 1))
    con_log(CON_RED, "the chime did not run: a program's sound may go on");
  status_state(ST_BOOT, "IOP modules");
  for (u32 i = M_CHIME + 1; i < NMODULES; i++)
    if (load(i, i == M_MXNET ? if_conf : 0, i == M_MXNET ? if_conf_len : 0) < 0)
      return -1;
  iop_last = mx_iop_last_module();
  return 0;
}

#ifdef MXLINK_EMU
/* make EMU=1, the test on PCSX2: host:mxlink-list.txt lists programs, a line
   each, "<status> <path> [args]": each started after the one before
   returned, its exit status compared with <status>. After the last the end
   marker, with the number of programs that did not return so. A line may
   leave mxlink (a loader, a kernel, an MXOS program): that run's end marker
   is then the other program's. */
static u32 emu_step __attribute__((section(".data"))) = 0;
static u32 emu_bad __attribute__((section(".data"))) = 0;
static s32 emu_want __attribute__((section(".data"))) = 0;

static int emu_next(void) {
  static char buf[1024], args[256];
  if (emu_step && returned) {
    int ok = last_status == emu_want;
    emu_bad += !ok;
    mx_printf("mxlink-emu: step %u: %s returned %d, %s %d\n", emu_step, last_path,
              (int)last_status, ok ? "as expected:" : "FAIL, expected", (int)emu_want);
  }
  if (read_small("host:mxlink-list.txt", buf, sizeof buf) < 0) {
    mx_printf("mxlink-emu: no host:mxlink-list.txt\n");
    mx_printf("@@PS2TEST_END@@ status=2\n");
    return 0;
  }
  /* line emu_step */
  char *l = buf;
  for (u32 i = 0; i < emu_step && *l; i++) {
    while (*l && *l != '\n')
      l++;
    if (*l)
      l++;
  }
  char *e = l;
  while (*e && *e != '\n' && *e != '\r')
    e++;
  *e = 0;
  if (!*l) {
    mx_printf("mxlink-emu: %u programs, %u not as expected\n", emu_step, emu_bad);
    mx_printf("@@PS2TEST_END@@ status=%u\n", emu_bad);
    return 0;
  }
  emu_step++;
  s32 want = 0, neg = *l == '-';
  for (l += neg; *l >= '0' && *l <= '9'; l++)
    want = want * 10 + (*l - '0');
  emu_want = neg ? -want : want;
  /* the words, each with its 0 */
  int argc = 0;
  u32 n = 0;
  while (*l) {
    while (*l == ' ')
      l++;
    if (!*l)
      break;
    while (*l && *l != ' ' && n < sizeof args - 1)
      args[n++] = *l++;
    args[n++] = 0;
    argc++;
  }
  mx_printf("mxlink-emu: step %u: %s, expecting %d\n", emu_step, args, (int)emu_want);
  cmd_launch(argc, args, n);
  return 1;
}
#endif

/* make SHOT=1, for tests on PCSX2 (no network there): where the start
   stops, the screen to host:mxlink.tga and the test end marker */
static void stopped(void) {
#ifdef MXLINK_SHOT
  mx_gs_save_tga(0, "host:mxlink.tga");
  mx_printf("@@PS2TEST_END@@ status=0\n");
#endif
  for (;;)
    mx_bios_sleep_thread();
}

static void screen(void) {
  con_line(ROW_TITLE, CON_WHITE, "mxlink %s (standalone)", MXLINK_VERSION);
  con_text(CON_COLS - 16, ROW_TITLE, CON_GREY, "maxsdk  ps2link");
  const char *ip = if_conf, *mask = ip + strlen(ip) + 1, *gw = mask + strlen(mask) + 1;
  con_line(ROW_NET, CON_WHITE, "Net:    %s  mask %s  gw %s  (%s)", ip, mask, gw, conf_from);
  con_line(ROW_HOST, CON_WHITE, "Boot:   %s%s", boot_path, restarts > 1 ? "  (restarted)" : "");
  extern char __text_start[], _end[];
  con_line(ROW_MEM, CON_WHITE, "Memory: mxlink %05x-%05x, modules %s", (u32)(uintptr_t)__text_start,
           (u32)(uintptr_t)_end, module_dir);
  con_line(ROW_HELP, CON_GREY, "ps2client -h %s execee host:<elf> [args]", ip);
  if (last_path[0])
    con_line(ROW_LAST, last_status ? CON_RED : CON_WHITE, "Last:   %s, exit status %d", last_path,
             (int)last_status);
}

/* the modules' directory: next to the ELF when its modules are there (not
   host:: a test's ELF from the PC uses the card's), else MODULE_DIR */
static void find_modules(void) {
  u32 dir = dir_of(boot_path);
  if (dir && dir < sizeof module_dir && strncmp(boot_path, "host", 4)) {
    memcpy(module_dir, boot_path, dir);
    module_dir[dir] = 0;
    int fd = module_open(M_MXNET);
    if (fd >= 0) {
      mx_fio_close(fd);
      return;
    }
  }
  strcpy(module_dir, MODULE_DIR);
}

int main(int argc, char **argv) {
  if (!restarts) {
    /* the first start: the loader's IOP, its threads and handlers */
    u32 n = argc > 0 && argv[0] ? strlen(argv[0]) : 0;
    if (n >= sizeof boot_path)
      n = 0;
    memcpy(boot_path, n ? argv[0] : "", n);
    boot_path[n] = 0;
#ifdef MXLINK_EMU
    (void)read_conf, (void)find_modules;
    strcpy(module_dir, "host:");
    conf_defaults();
#else
    if (mx_sif_init() >= 0) {
      find_modules();
      read_conf();
    } else {
      strcpy(module_dir, MODULE_DIR);
      conf_defaults();
    }
#endif
    restart();
  }

  con_init();
  screen();
  status_state(ST_BOOT, "IOP");
  mx_debug_sinks(MX_SINK_SIO);
  if (boot_iop() < 0) {
    status_state(ST_BOOT, "failed");
    stopped();
  }
  /* the tty is up (mxfast): the debug output to ps2client too */
  mx_debug_sinks(MX_SINK_SIO | MX_SINK_TTY);
  if (cmd_init() < 0) {
    con_log(CON_RED, "the command thread did not start");
    stopped();
  }
  if (chime)
    con_log(CON_GREY, "sound reset: %d voices were on, auto DMA %d", chime >> 2 & 63,
            chime >> 8 & 3);
  if (returned) {
    con_log(last_status ? CON_RED : CON_GREEN, "%s returned, exit status %d", last_path,
            (int)last_status);
#ifndef MXLINK_EMU
    /* the host's runner: the end of its program */
    mx_printf("@@PS2TEST_END@@ status=%d\n", (int)last_status);
#endif
  }
  con_log(CON_GREEN, "mxlink %s ready", MXLINK_VERSION);
#ifdef MXLINK_EMU
  if (!launch_argc && emu_next()) {
    returned = 0;
    mx_bios_exit_delete_thread();
  }
#endif
  returned = 0;
  if (launch_argc) {
    int argc = launch_argc;
    launch_argc = 0;
    exec_swap(launch_swap[0] ? launch_swap : 0);
    cmd_launch(argc, launch_args, launch_len);
  } else {
    status_state(ST_READY, 0);
  }
  /* the main thread ends; the command thread serves */
  mx_bios_exit_delete_thread();
  return 0;
}

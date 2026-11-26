/* Programs: the ELF read through the IOP's file server and put in place by
   the EE, where ps2link has the IOP do it (SifLoadElf). By what the ELF is:

   - an MXOS program (libmxk: its "MXK" note, kernel version 10 or later):
     mx OS's kernel runs it. The kernel (KERNEL_PATH) is started as below,
     with the program and its arguments after its own path;
   - a loader (a segment below 1 MiB: ps2link, mxlink itself) or a kernel
     (all in the last MiB, MX_KERNEL_LO: MXKERNEL.ELF): it gets the machine
     as from a boot loader, by ExecPS2, and mxlink ends;
   - any other program (a standalone ELF on libmx, ps2sdk's): started in a
     thread of its own, as ps2link starts one, with ps2link's argument
     block. libmx programs return by <mx/loader.h>'s ret (mx_exit), the
     others by the BIOS's Exit, which hook.S turns into the same return;
     mxlink then starts again, the IOP kept when the program left it so. */

#include <mx/bios.h>
#include <mx/cpu.h>
#include <mx/debug.h>
#include <mx/hw/formats.h>
#include <mx/loader.h>
#include <mx/sif.h>
#include <mx/string.h>

#include "mxlink.h"

/* the kernel MXOS programs are run by */
#ifndef KERNEL_PATH
#define KERNEL_PATH "mc0:/MXOS/MXKERNEL.ELF"
#endif

struct ehdr {
  u8 ident[16];
  u16 type, machine;
  u32 version, entry, phoff, shoff, flags;
  u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct phdr {
  u32 type, offset, vaddr, paddr, filesz, memsz, flags, align;
};

/* EE kernel CreateThread parameters */
struct thread_param {
  int status;
  void *func;
  void *stack;
  int stack_size;
  void *gp;
  int initial_priority;
  int current_priority;
  u32 attr, option;
};

#define PT_LOAD 1
#define PT_NOTE 4
#define MXK_NOTE_TYPE 1 /* <mx/kernel.h>: the note libmxk's programs carry */
#define MAX_PHDRS 16
#define LOW 0x00100000u
#define TOP 0x02000000u
/* below LOW: loaders (ps2link, mxlink itself at 0x94000), above the EE
   kernel; started by ExecPS2 */
#define LOADER_LOW 0x00090000u
#define USER_PRIO 64

static int user_tid; /* 0: no program */
static struct mx_loader_args largs;
static u8 user_stack[16 * 1024] __attribute__((aligned(16)));

int exec_running(void) { return user_tid != 0; }

void exec_kill(void) {
  if (!user_tid)
    return;
  mx_bios_terminate_thread(user_tid);
  mx_bios_delete_thread(user_tid);
  user_tid = 0;
}

static int fail(int fd, const char *path, const char *what) {
  if (fd >= 0)
    mx_fio_close(fd);
  con_log(CON_RED, "%s: %s", path, what);
  return -1;
}

/* argv from ps2link's packet: argc strings one after the other */
static void set_args(int argc, const char *args, u32 len) {
  struct mx_args *a = &largs.args;
  if (len > sizeof a->payload)
    len = sizeof a->payload;
  memcpy(a->payload, args, len);
  a->payload[sizeof a->payload - 1] = 0;
  if (argc > MX_MAX_ARGS)
    argc = MX_MAX_ARGS;
  u32 t = 0;
  int i = 0;
  while (i < argc && t < sizeof a->payload) {
    a->argv[i++] = &a->payload[t];
    t += strlen(&a->payload[t]) + 1;
  }
  a->argc = i;
}

/* The MXOS program's kernel version from its "MXK" note: 0 none. */
static u32 mxk_version(int fd, const struct phdr *ph, u32 n) {
  for (u32 i = 0; i < n; i++) {
    const struct phdr *p = &ph[i];
    u32 w[32];
    if (p->type != PT_NOTE || p->filesz < 16 || p->filesz > sizeof w ||
        mx_fio_lseek(fd, (s32)p->offset, MX_FIO_SEEK_SET) != (int)p->offset ||
        mx_fio_read(fd, w, p->filesz) != (int)p->filesz)
      continue;
    /* notes {namesz 4, descsz, type, "MXK\0", desc}: MXK_NOTE_TYPE's desc
       is {version, where its loader words go} */
    for (u32 k = 0; k + 4 <= p->filesz / 4;) {
      u32 dw = (w[k + 1] + 3) / 4;
      if (w[k] != 4 || k + 4 + dw > p->filesz / 4)
        break;
      if (!memcmp(&w[k + 3], "MXK", 4) && w[k + 2] == MXK_NOTE_TYPE && w[k + 1] == 8)
        return w[k + 4];
      k += 4 + dw;
    }
  }
  return 0;
}

static const char *next_swap;
void exec_swap(const char *swap) { next_swap = swap; }

static struct ehdr eh;
static struct phdr ph[MAX_PHDRS];

/* the ELF's headers: fd, or -1 (reported) */
static int open_elf(const char *path) {
  int fd = mx_fio_open(path, MX_FIO_RDONLY);
  if (fd < 0)
    return fail(-1, path, "cannot open");
  if (mx_fio_read(fd, &eh, sizeof eh) != sizeof eh || eh.ident[0] != 0x7f ||
      eh.ident[1] != 'E' || eh.ident[2] != 'L' || eh.ident[3] != 'F' ||
      eh.machine != 8 /* MIPS */)
    return fail(fd, path, "not a MIPS ELF");
  if (eh.phentsize != sizeof(struct phdr) || eh.phnum == 0 || eh.phnum > MAX_PHDRS)
    return fail(fd, path, "unexpected program headers");
  u32 phbytes = eh.phnum * sizeof(struct phdr);
  if (mx_fio_lseek(fd, (s32)eh.phoff, MX_FIO_SEEK_SET) != (int)eh.phoff ||
      mx_fio_read(fd, ph, phbytes) != (int)phbytes)
    return fail(fd, path, "cannot read the program headers");
  return fd;
}

/* the segments in place: their bytes, -1 (reported) */
static int load_segments(int fd, const char *path) {
  u32 bytes = 0;
  for (u32 i = 0; i < eh.phnum; i++) {
    const struct phdr *p = &ph[i];
    if (p->type != PT_LOAD || p->memsz == 0)
      continue;
    u8 *d = (u8 *)(uintptr_t)p->vaddr;
    if (p->filesz && (mx_fio_lseek(fd, (s32)p->offset, MX_FIO_SEEK_SET) != (int)p->offset ||
                      mx_fio_read(fd, d, p->filesz) != (int)p->filesz))
      return fail(fd, path, "cannot read a segment");
    memset(d + p->filesz, 0, p->memsz - p->filesz);
    bytes += p->memsz;
  }
  mx_fio_close(fd);
  mx_bios_flush_cache(0);
  mx_bios_flush_cache(2);
  return (int)bytes;
}

/* The segments checked, before any is loaded (a bad one leaves memory as it
   was): 0, -1 (reported). *loader: one below 1 MiB; *top: all in the last
   MiB; *vm: segments in maxsdk's VM window. */
static int check_segments(int fd, const char *path, int *loader, int *top, int *vm) {
  extern char __text_start[], __stack[], __stack_size[];
  u32 self_start = (u32)(uintptr_t)__text_start;
  u32 self_end = (u32)(uintptr_t)__stack + (u32)(uintptr_t)__stack_size;
  int n = 0, high = 0;
  *loader = *top = *vm = 0;
  for (u32 i = 0; i < eh.phnum; i++) {
    const struct phdr *p = &ph[i];
    if (p->type != PT_LOAD || p->memsz == 0)
      continue;
    if (p->vaddr >= MX_VM_BASE && p->vaddr < MX_VM_LIMIT) {
      (*vm)++;
      continue;
    }
    n++;
    if (p->vaddr >= LOADER_LOW && p->vaddr < LOW)
      *loader = 1;
    if (p->vaddr >= MX_KERNEL_LO)
      high++;
    if (p->filesz > p->memsz || p->vaddr < LOADER_LOW || p->vaddr + p->memsz > TOP ||
        p->vaddr + p->memsz < p->vaddr) {
      con_log(CON_RED, "segment %u at %08x, %u bytes: not in %08x-%08x", i, p->vaddr, p->memsz,
              LOADER_LOW, TOP);
      return fail(fd, path, "a segment is not where mxlink can load it");
    }
    /* not over mxlink itself, its stack included */
    if (p->vaddr < self_end && p->vaddr + p->memsz > self_start) {
      con_log(CON_RED, "segment %u at %08x, %u bytes: over mxlink at %08x-%08x", i, p->vaddr,
              p->memsz, self_start, self_end);
      return fail(fd, path, "it would overwrite mxlink");
    }
  }
  *top = n && high == n;
  return 0;
}

/* A loader or a kernel gets the machine, as from a boot loader: ExecPS2
   resets the EE kernel (our threads and handlers go; memory stays) and
   starts it with the arguments. Returns only when it failed. */
static int exec_ps2(int fd, const char *path, const char *what) {
  int bytes = load_segments(fd, path);
  if (bytes < 0)
    return -1;
  con_log(CON_YELLOW, "  %s (%u KiB, entry %08x): started by ExecPS2, mxlink ends", what,
          (u32)bytes >> 10, eh.entry);
  mx_debug_flush();
  mx_bios_disable_dmac(MX_DMAC_SIF0);
  mx_bios_exec_ps2((void *)(uintptr_t)eh.entry, 0, largs.args.argc, largs.args.argv);
  return fail(-1, path, "ExecPS2 returned");
}

/* An MXOS program: the kernel, with argv {KERNEL_PATH, the program, its
   arguments} */
static int exec_mxos(const char *path, u32 version) {
  con_log(CON_WHITE, "  an MXOS program (kernel version %u): through %s", version, KERNEL_PATH);
  struct mx_args *a = &largs.args;
  static char kernel[] = KERNEL_PATH;
  if (a->argc >= MX_MAX_ARGS)
    a->argc = MX_MAX_ARGS - 1;
  for (int i = a->argc; i > 0; i--)
    a->argv[i] = a->argv[i - 1];
  a->argv[0] = kernel;
  a->argc++;
  int fd = open_elf(kernel), loader, top, vm;
  if (fd < 0)
    return -1;
  if (check_segments(fd, kernel, &loader, &top, &vm) < 0)
    return -1;
  if (!top || vm)
    return fail(fd, kernel, "not a kernel (all in the last MiB)");
  (void)path;
  return exec_ps2(fd, kernel, "the kernel");
}

int exec_elf(int argc, const char *args, u32 args_len) {
  if (user_tid) {
    con_log(CON_RED, "a program is running already");
    return -1;
  }
  set_args(argc < 1 ? 1 : argc, args, args_len);
  const char *path = largs.args.argv[0];
  if (exec_returns())
    con_log(CON_WHITE, "exec %s (%u returned before, the last with status %d)", path,
            exec_returns(), (int)exec_last_status());
  else
    con_log(CON_WHITE, "exec %s", path);

  int fd = open_elf(path), loader, top, vm;
  if (fd < 0)
    return -1;
  u32 version = mxk_version(fd, ph, eh.phnum);
  if (version >= 10) {
    mx_fio_close(fd);
    return exec_mxos(path, version);
  }
  if (version)
    return fail(fd, path, "an MXOS program of an old kernel version: rebuild it");
  if (check_segments(fd, path, &loader, &top, &vm) < 0)
    return -1;
  if (vm)
    return fail(fd, path, "VM segments without libmxk's note: not a program mxlink can start");
  if (loader)
    return exec_ps2(fd, path, "a loader");
  if (top)
    return exec_ps2(fd, path, "a kernel");

  int bytes = load_segments(fd, path);
  if (bytes < 0)
    return -1;
  con_log(CON_GREY, "  %u KiB loaded, entry %08x", (u32)bytes >> 10, eh.entry);

  extern char __stack[], __stack_size[];
  u32 self_end = (u32)(uintptr_t)__stack + (u32)(uintptr_t)__stack_size;
  struct thread_param tp = {0};
  tp.func = (void *)(uintptr_t)eh.entry;
  tp.stack = user_stack;
  tp.stack_size = sizeof user_stack;
  tp.initial_priority = USER_PRIO;
  int tid = mx_bios_create_thread(&tp);
  if (tid < 0)
    return fail(-1, path, "cannot create its thread");
  /* ps2link's block: the address of the thread id */
  largs.pid = (u32)(uintptr_t)&user_tid;
  /* the way back for maxsdk programs: only from the resident mxlink (below
     the programs; mxlink-high is in their memory) */
  int resident = self_end <= LOW;
  largs.ret_magic = resident ? MX_LOADER_RET : 0;
  largs.ret = mxlink_return;
  largs.launch_magic = resident ? MX_LOADER_LAUNCH : 0;
  largs.launch = mxlink_launch;
  largs.swap = next_swap;
  largs.kernel_magic = 0;
  largs.kernel = 0;
  next_swap = 0;
  /* and for the others (ps2sdk's, older maxsdk ones): their Exit */
  if (resident)
    mx_bios_set_syscall(4, mxlink_exit_hook);

  exec_started(path);
  status_state(ST_RUNNING, path);
  /* from here the program owns the IOP's SIF replies and the screen: the
     debug output to the serial port only (con_log) */
  mx_debug_flush();
  mx_debug_sinks(MX_SINK_SIO);
  user_tid = tid;
  if (mx_bios_start_thread(tid, &largs) < 0) {
    user_tid = 0;
    mx_bios_delete_thread(tid);
    return fail(-1, path, "cannot start its thread");
  }
  return 0;
}

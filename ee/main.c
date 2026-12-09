/* mxlink, the host link, as an app (mx OS step 2e-4; libs/maxsdk/docs/
   mx-os-apps-plan.md): a service beside every program in front, on the
   kernel's general interface only (kernel version 52). A text service: what
   it has to say goes to the kernel's log (mx_printf), which the shell shows
   as its console, and the host's console; no screen of its own.

   - ps2client's commands, which the kernel passes on by the host link's IOP
     channel (MX_IOP_CHANNEL_HOST): execee, dumpreg (ps2client's ping), and
     from kernel version 21 dumpmem, writemem, gsexec, startvu and stopvu;
     the kernel keeps the reset and the IOP's exception, and serves all of
     them while this service is not there (a game that took all memory, a
     ps2sdk program);
   - the kernel's events: the end of a program the host started, with the
     test end marker for the host's runner (the kernel prints none while a
     service is beside); while a process it started is left (whose parent
     ended before it, this service's child since kernel version 55) the run
     goes on with that one;
   - its port "mxlink": requests from other processes (the shell): "status".

   Beside a game it sleeps: no thread wakes but for a host command, a
   request or a program's end (kernel version 52: none of the kernel's
   hints, mx_proc_event_mask(0); it does not read the log).

   Started by the host (`execee host:mxlink.elf marker`), it prints the
   end marker itself once it is the service, so that the run ends there. */

#include <mx/debug.h>
#include <mx/mem.h>
#include <mx/cpu.h>
#include <mx/iop.h>
#include <mx/kernel.h>
#include <mx/loader.h>
#include <mx/msg.h>
#include <mx/proc.h>
#include <mx/sif.h>
#include <mx/string.h>
#include <mx/thread.h>

#include <stdarg.h>

#include "../common/pko.h"

MX_CORE_HEAP(128 << 10);

static int events, requests, channel;
static volatile u32 ends, last_status, host_cmds;
/* the program the host started, until its end; then one it left (its
   orphans), until the last one's end */
static volatile int host_child;
/* the run's own program and its exit status: the run's status, as a
   shell's $? is the program's, not its children's (a test whose program
   ended beside its child had the child's: a failure passed) */
static volatile int host_run, host_run_status;
static void run_start(int id) { host_child = host_run = id, host_run_status = 0; }

/* ---- ps2client's commands (../common/pko.c, the side's functions) ------- */

void pko_log(int bad, const char *fmt, ...) {
  (void)bad;
  char line[160];
  va_list ap;
  va_start(ap, fmt);
  mx_vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  mx_printf("mxlink: %s\n", line);
}

int pko_mem_read(u32 phys, void *to, u32 n) { return mx_phys_read(phys, to, n); }
int pko_mem_write(u32 phys, const void *from, u32 n) { return mx_phys_write(phys, from, n); }
void pko_mem_written(void) {}

/* the shell: its role from the kernel (version 26: the card's configuration
   names its path), by its file's name before */
static int is_shell(const struct mx_proc_info *p) {
  if (mx__kernel && mx__kernel->version >= 26)
    return (p->flags & MX_PROC_SHELL) != 0;
  u32 l = strlen(p->name);
  return l >= 11 && !strcmp(p->name + l - 11, "MXSHELL.ELF");
}

/* the program in front: its process, 0 none; *shell when it is the shell */
static int front(int *shell) {
  struct mx_proc_info p[4];
  int n = mx_proc_list(p, 4);
  *shell = 0;
  for (int i = 0; i < n && i < 4; i++)
    if (p[i].state == MX_PROC_FRONT) {
      *shell = is_shell(&p[i]);
      return p[i].id;
    }
  return 0;
}

/* whether process id is the shell; 0 also when it is gone */
static int proc_shell(int id, int *found) {
  struct mx_proc_info p[4];
  int n = mx_proc_list(p, 4);
  *found = 0;
  for (int i = 0; i < n && i < 4; i++)
    if (p[i].id == id) {
      *found = 1;
      return is_shell(&p[i]);
    }
  return 0;
}

/* The run's swap file on host: (kernel version 28), when the host gives
   one: host:mxswap.txt, "host:<path> [MiB]" (the runner's HOSTSWAP); 0 none */
static const char *host_swap(void) {
  static char swap[64];
  int fd = mx_fio_open("host:mxswap.txt", MX_FIO_RDONLY);
  if (fd < 0)
    return 0;
  int n = mx_fio_read(fd, swap, sizeof swap - 1);
  mx_fio_close(fd);
  if (n <= 0)
    return 0;
  swap[n] = 0;
  for (int i = 0; i < n; i++)
    if (swap[i] == '\r' || swap[i] == '\n')
      swap[i] = 0;
  return !strncmp(swap, "host:", 5) ? swap : 0;
}

/* the processes id started, and theirs, ended first (a process group: the
   shell's downloader beside it). Left over, each would be this one's child
   after the shell's end (kernel version 55), the host's run (on_events) would
   go on until it ended and its end marker never came, and the kernel would
   start no shell while one ran beside. */
static int is_below(const struct mx_proc_info *p, int n, int id, int top) {
  for (int hops = 0; hops < 8 && id > 0; hops++) {
    int parent = 0;
    for (int i = 0; i < n; i++)
      if (p[i].id == id)
        parent = p[i].parent;
    if (parent == top)
      return 1;
    id = parent;
  }
  return 0;
}
static void end_below(int top) {
  static struct mx_proc_info p[16];
  for (int round = 0; round < 50; round++) {
    int n = mx_proc_list(p, 16), any = 0;
    if (n > 16)
      n = 16;
    for (int i = 0; i < n; i++)
      if (p[i].id != top && is_below(p, n, p[i].id, top)) {
        mx_proc_kill(p[i].id, 0);
        any = 1;
      }
    if (!any)
      return;
    mx_sleep_us(20000); /* until they are gone (not its children: no wait) */
  }
  mx_printf("mxlink: the shell's processes did not end\n");
}

/* Nothing in front, for a command of the host: the shell ends, with what it
   started (the text screen after it, until the next reset); another program
   stays and the command is refused. 0, or -1. */
int pko_files_free(const char *what) {
  int shell, id = front(&shell);
  if (!id)
    return 0;
  if (!shell) {
    mx_printf("mxlink: %s: not while a program runs\n", what);
    return -1;
  }
  int st;
  end_below(id);
  if (mx_proc_kill(id, 0) < 0 || mx_proc_wait(id, &st, 0) < 0) {
    mx_printf("mxlink: %s: the shell did not end\n", what);
    return -1;
  }
  return 0;
}

/* execee: the program started and given the front, the shell ended for it */
static void execee(const u8 *p, u32 len) {
  int argc;
  const char *args;
  u32 n;
  if (pko_execee_args(p, len, &argc, &args, &n) < 0 || pko_files_free("execee") < 0)
    return;
  int id = mx_proc_spawn(argc, args, n, host_swap());
  /* kernel version 63: a spawn runs beside; the host's run is in front
     (this one is the front's manager for it, as the shell for a game) */
  if (id > 0)
    mx_front_give(id);
  if (id < 0) {
    mx_printf("mxlink: execee %s: did not start\n", args);
    /* the run's end: a refused program (not an MXOS one) ends it as a
       program that could not be found would (127) */
    mx_printf("@@PS2TEST_END@@ status=127\n");
    return;
  }
  run_start(id);
}

/* the kernel's packets of the host link, one at a time */
static void on_host(void *arg) {
  (void)arg;
  static u8 buf[MX_MSG_MAX + 1];
  for (;;) {
    struct mx_msg m;
    if (mx_msg_receive(channel, buf, MX_MSG_MAX, &m) < 0)
      return;
    u32 len = m.len < MX_MSG_MAX ? m.len : MX_MSG_MAX;
    buf[len] = 0;
    if (m.from != 0 || len < PKO_HDR + 3)
      continue;
    host_cmds++;
    if (pko_be32(buf) == PKO_EXECEE_CMD)
      execee(buf, len);
    else
      pko_serve(buf, len);
  }
}

/* ---- the rest ----------------------------------------------------------- */

/* the kernel's events: a program in front ended */
static void on_events(void) {
  for (;;) {
    struct mx_event e;
    struct mx_msg m;
    if (mx_msg_receive(events, &e, sizeof e, &m) < 0)
      return;
    if (m.from != 0 || e.type != MX_EVENT_END)
      continue;
    ends++;
    last_status = (u32)e.status;
    if (e.proc == host_run)
      host_run_status = e.status;
    if (e.proc == host_child) {
      /* the host's run goes on while a process it started is left: one
         whose parent ended before it is this one's child now (kernel
         version 55), the one in front first */
      static struct mx_proc_info p[8];
      int n = mx__kernel->version >= 55 ? mx_proc_list(p, 8) : 0, me = mx_proc_self(), next = 0;
      for (int i = n < 8 ? n - 1 : 7; i >= 0; i--)
        if (p[i].parent == me && p[i].id != e.proc)
          next = p[i].id;
      host_child = next;
      if (!next)
        mx_printf("@@PS2TEST_END@@ status=%d\n", host_run_status);
    }
  }
}

/* requests on "mxlink": "status" answers a line of text */
static void serve(void *arg) {
  (void)arg;
  static char req[MX_MSG_MAX], rep[MX_MSG_MAX];
  for (;;) {
    struct mx_msg m;
    int id = mx_msg_receive(requests, req, sizeof req - 1, &m);
    if (id < 0)
      return;
    req[m.len < sizeof req ? m.len : sizeof req - 1] = 0;
    int n, shell;
    if (!strcmp(req, "status"))
      n = mx_snprintf(rep, sizeof rep,
                      "mxlink: front %d, %u ends (last %d), %u host commands", front(&shell), ends,
                      (int)last_status, host_cmds);
    else
      n = mx_snprintf(rep, sizeof rep, "mxlink: unknown request");
    mx_msg_reply(id, rep, (u32)n + 1);
  }
}

/* a test (PCSX2, no host link there): the shell in front ends after 3 s as
   for a host's command; then the program arg names starts as an execee's
   (its end marker ends the run), or without one the end marker says how */
static void test_stop(void *arg) {
  const char *prog = arg;
  mx_sleep_us(3000000);
  int shell, id = front(&shell);
  mx_printf("mxlink: test: in front %d (shell %d); ending it\n", id, shell);
  int r = pko_files_free("test");
  mx_printf("mxlink: test: %d, in front now %d\n", r, front(&shell));
  if (prog && r == 0) {
    int c = mx_proc_spawn(1, prog, (u32)strlen(prog) + 1, 0);
    if (c > 0)
      mx_front_give(c);
    mx_printf("mxlink: test: %s: process %d\n", prog, c);
    if (c > 0) {
      run_start(c);
      return;
    }
  }
  mx_printf("@@PS2TEST_END@@ status=%d\n", r < 0 || front(&shell) ? 1 : 0);
}

static u8 stacks[3][8 << 10] MX_ALIGNED(16) MX_IRQ_DATA; /* stacks: the core's interrupt part */

int main(int argc, char **argv) {
  if (!mx__kernel || mx__kernel->version < 52)
    return 1; /* the kernel serves the host itself then (reset, execee, ping) */
  events = mx_port_create("mxlink.events");
  requests = mx_port_create("mxlink");
  channel = mx_port_create("mxlink.host");
  if (events < 0 || requests < 0 || channel < 0 || mx_proc_events(events) < 0 ||
      mx_iop_channel(MX_IOP_CHANNEL_HOST, channel) < 0 || mx_proc_event_mask(0) < 0) {
    mx_printf("mxlink: no ports, events or the host link's channel\n");
    return 1;
  }
  mx_thread_start(serve, 0, stacks[0], sizeof stacks[0], MX_PRIO_HANDLER + 8);
  mx_thread_start(on_host, 0, stacks[1], sizeof stacks[1], MX_PRIO_HANDLER + 8);
  int first = mx_proc_service();
  if (first < 0) {
    mx_printf("mxlink: cannot be a service here\n");
    return 1;
  }
  mx_printf("mxlink: the host link, a service (process %d); in front: process %d\n",
            mx_proc_self(), first);
  /* in front: the shell, or none; on PCSX2 host:mxload.txt's, the run's */
  /* by its id, in front or not: it may have started another beside it
     already (then the other is in front) */
  int found, shell = first > 0 ? proc_shell(first, &found) : 0;
  if (first > 0 && found && !shell)
    run_start(first);
  if (argc > 1 && !strcmp(argv[1], "test-stop"))
    mx_thread_start(test_stop, argc > 2 ? argv[2] : 0, stacks[2], sizeof stacks[2], MX_PRIO_HANDLER + 8);
  if (argc > 1 && !strcmp(argv[1], "marker"))
    mx_printf("@@PS2TEST_END@@ status=0\n");
  on_events();
  return 0;
}

/* ps2client's commands that both EE sides of mxlink serve the same way
   (pko.h): dumpreg, dumpmem, writemem, gsexec, startvu and stopvu, and the
   check of execee's arguments. */

#include <mx/cpu.h>
#include <mx/debug.h>
#include <mx/hw/regs.h>
#include <mx/sif.h>
#include <mx/string.h>
#include <mx/thread.h>

#include "pko.h"

/* a path of the packet, at most PKO_MAX_PATH bytes there; without a device
   it is ps2client's (host:), as ps2client's ping (a dumpreg to
   "ps2client.ping") expects */
static void path_of(char *d, const u8 *s, const u8 *end) {
  char t[PKO_MAX_PATH];
  u32 n = 0;
  while (n < PKO_MAX_PATH - 1 && s + n < end && s[n])
    t[n] = (char)s[n], n++;
  t[n] = 0;
  int dev = 0;
  for (u32 i = 0; i < n; i++)
    dev |= t[i] == ':';
  mx_snprintf(d, PKO_MAX_PATH, dev ? "%s" : "host:%s", t);
}

/* ps2link.irx's RPC server (iop/nprintf.c) */
#define NPM_SID 0x014d704eu
#define NPM_LINK 3

int pko_link_send(u32 kind, u32 kernel_version) {
  static struct mx_sif_client npm;
  static struct {
    u32 kind, kernel;
    char version[16];
  } link MX_DMA_LINES;
  static u32 answer[4] MX_DMA_LINES;
  if (!mx_sif_bound(&npm) && mx_sif_bind_tries(&npm, NPM_SID, 3) < 0)
    return -1;
  link.kind = kind;
  link.kernel = kernel_version;
  memset(link.version, 0, sizeof link.version);
  strcpy(link.version, MXLINK_VERSION);
  return mx_sif_call(&npm, NPM_LINK, &link, sizeof link, (void *)MX_UNCACHED(answer), 0) < 0 ? -1
                                                                                          : 0;
}

int pko_execee_args(const u8 *p, u32 len, int *argc, const char **args, u32 *args_len) {
  if (len < PKO_HDR + 4)
    return -1;
  int n = (int)pko_be32(p + PKO_HDR);
  const char *a = (const char *)p + PKO_HDR + 4;
  u32 room = len - PKO_HDR - 4, at = 0;
  for (int i = 0; i < n; i++) {
    while (at < room && a[at])
      at++;
    if (at++ >= room) {
      pko_log(1, "execee: broken arguments");
      return -1;
    }
  }
  if (n < 1) {
    pko_log(1, "execee: no program");
    return -1;
  }
  *argc = n, *args = a, *args_len = at;
  return 0;
}

/* ---- dumpreg: the register sets of ps2link ------------------------------ */

static const u32 dma_regs[] = {
    0x1000e000, 0x1000e010, 0x1000e020, 0x1000e030, 0x1000e040, 0x1000e050, 0x1000e060,
    0x1000f520, 0x10008000, 0x10008010, 0x10008020, 0x10008030, 0x10008040, 0x10008050,
    0x10009000, 0x10009010, 0x10009020, 0x10009030, 0x10009040, 0x10009050, 0x1000a000,
    0x1000a010, 0x1000a020, 0x1000a030, 0x1000a040, 0x1000a050, 0x1000b000, 0x1000b010,
    0x1000b020, 0x1000b400, 0x1000b410, 0x1000b420, 0x1000b430, 0x1000c000, 0x1000c010,
    0x1000c020, 0x1000c400, 0x1000c410, 0x1000c420, 0x1000c430, 0x1000c800, 0x1000c810,
    0x1000c820, 0x1000d000, 0x1000d010, 0x1000d020, 0x1000d080, 0x1000d400, 0x1000d410,
    0x1000d420, 0x1000d430, 0x1000d480};
static const u32 intc_regs[] = {0x1000F000, 0x1000F010};
static const u32 timer_regs[] = {0x10000000, 0x10000010, 0x10000020, 0x10000030, 0x10000800,
                                 0x10000810, 0x10000820, 0x10000830, 0x10001000, 0x10001010,
                                 0x10001020, 0x10001800, 0x10001810, 0x10001820};
static const u32 gs_regs[] = {0x12001000, 0x12001080};
static const u32 sif_regs[] = {0x1000F230};
static const u32 fifo_regs[] = {0x10005000, 0x10007000};
static const u32 gif_regs[] = {0x10003020, 0x10003040, 0x10003050, 0x10003060,
                               0x10003070, 0x10003080, 0x10003090, 0x100030a0};
static const u32 vif0_regs[] = {0x10003800, 0x10003810, 0x10003820, 0x10003830, 0x10003840,
                                0x10003850, 0x10003860, 0x10003870, 0x10003880, 0x10003890,
                                0x100038d0, 0x10003900, 0x10003910, 0x10003920, 0x10003930,
                                0x10003940, 0x10003950, 0x10003960, 0x10003970};
static const u32 vif1_regs[] = {0x10003c00, 0x10003c10, 0x10003c20, 0x10003c30, 0x10003c40,
                                0x10003c50, 0x10003c60, 0x10003c70, 0x10003c80, 0x10003c90,
                                0x10003ca0, 0x10003cb0, 0x10003cc0, 0x10003cd0, 0x10003ce0,
                                0x10003d00, 0x10003d10, 0x10003d20, 0x10003d30, 0x10003d40,
                                0x10003d50, 0x10003d60, 0x10003d70};
static const u32 ipu_regs[] = {0x10002000, 0x10002010, 0x10002020, 0x10002030};

#define SET(a) {a, sizeof a / sizeof a[0]}
static const struct {
  const u32 *r;
  u32 n;
} reg_sets[] = {/* in ps2link's order: REGDMA .. REGIPU, REGALL (10) is all of them */
                SET(dma_regs),  SET(intc_regs), SET(timer_regs), SET(gs_regs),  SET(sif_regs),
                SET(fifo_regs), SET(gif_regs),  SET(vif0_regs),  SET(vif1_regs), SET(ipu_regs)};

/* the buffer of the commands: one command at a time */
static u8 data_buf[8 << 10] MX_ALIGNED(64);

static void dump_reg(const u8 *p, const u8 *end) {
  u32 *w = (u32 *)data_buf, which = pko_be32(p + PKO_HDR), n = 0;
  char path[PKO_MAX_PATH];
  path_of(path, p + PKO_HDR + 4, end);
  if (pko_files_free("dumpreg") < 0)
    return;
  for (u32 s = 0; s < 10; s++)
    if (which == s || which == 10)
      for (u32 i = 0; i < reg_sets[s].n && n < sizeof data_buf / 4; i++)
        w[n++] = MX_R32(reg_sets[s].r[i]);
  if (!n) {
    /* REGVU0, REGVU1: not yet */
    pko_log(1, "dumpreg %u: not supported", which);
    return;
  }
  int fd = mx_fio_open(path, MX_FIO_WRONLY | MX_FIO_CREAT | MX_FIO_TRUNC);
  if (fd < 0) {
    pko_log(1, "dumpreg: cannot open %s", path);
    return;
  }
  mx_fio_write(fd, w, n * 4);
  mx_fio_close(fd);
}

/* dumpmem and writemem: offset, size, path; the EE's physical memory */
static void dump_mem(const u8 *p, const u8 *end) {
  u32 off = pko_be32(p + PKO_HDR), size = pko_be32(p + PKO_HDR + 4);
  char path[PKO_MAX_PATH];
  path_of(path, p + PKO_HDR + 8, end);
  if (pko_files_free("dumpmem") < 0)
    return;
  pko_log(0, "dumpmem %08x, %u bytes -> %s", off, size, path);
  int fd = mx_fio_open(path, MX_FIO_WRONLY | MX_FIO_CREAT | MX_FIO_TRUNC);
  if (fd < 0) {
    pko_log(1, "dumpmem: cannot open %s", path);
    return;
  }
  for (u32 done = 0; done < size;) {
    u32 n = size - done < sizeof data_buf ? size - done : sizeof data_buf;
    if (pko_mem_read(off + done, data_buf, n) < 0 || mx_fio_write(fd, data_buf, n) < 0) {
      pko_log(1, "dumpmem: failed at %08x", off + done);
      break;
    }
    done += n;
  }
  mx_fio_close(fd);
}

static void write_mem(const u8 *p, const u8 *end) {
  u32 off = pko_be32(p + PKO_HDR), size = pko_be32(p + PKO_HDR + 4);
  char path[PKO_MAX_PATH];
  path_of(path, p + PKO_HDR + 8, end);
  if (pko_files_free("writemem") < 0)
    return;
  pko_log(0, "writemem %s -> %08x, %u bytes", path, off, size);
  int fd = mx_fio_open(path, MX_FIO_RDONLY);
  if (fd < 0) {
    pko_log(1, "writemem: cannot open %s", path);
    return;
  }
  for (u32 done = 0; done < size;) {
    u32 n = size - done < sizeof data_buf ? size - done : sizeof data_buf;
    int r = mx_fio_read(fd, data_buf, n);
    if (r <= 0 || pko_mem_write(off + done, data_buf, (u32)r) < 0) {
      pko_log(1, "writemem: failed at %08x", off + done);
      break;
    }
    done += (u32)r;
  }
  mx_fio_close(fd);
  pko_mem_written();
}

/* gsexec: size, path: up to 128 bytes of GIF packet sent by PATH3 */
static void gs_exec(const u8 *p, const u8 *end) {
  u32 size = pko_be16(p + PKO_HDR);
  char path[PKO_MAX_PATH];
  path_of(path, p + PKO_HDR + 2, end);
  if (pko_files_free("gsexec") < 0)
    return;
  int fd = mx_fio_open(path, MX_FIO_RDONLY);
  if (fd < 0) {
    pko_log(1, "gsexec: cannot open %s", path);
    return;
  }
  int n = mx_fio_read(fd, data_buf, 128);
  mx_fio_close(fd);
  if (n < 0)
    return;
  if (size > 128)
    size = 128;
  pko_log(0, "gsexec %s, %u bytes", path, size);
  mx_dcache_writeback(data_buf, 128);
  MX_R32(MX_DMA_GIF_QWC) = size / 16;
  MX_R32(MX_DMA_GIF_MADR) = mx_paddr_of(data_buf).v;
  MX_R32(MX_DMA_GIF_CHCR) = 0x101;
  for (int i = 0; i < 1000 && (MX_R32(MX_DMA_GIF_CHCR) & 0x100); i++)
    mx_sleep_us(100);
}

/* ctc2 $8, vi28 (FBRST) as a word: the assembler takes it only with -mvu0 */
static void fbrst(u32 v) {
  __asm__ volatile("move $8, %0\n\t.word 0x48c8e000\n\tsync.p" : : "r"(v) : "$8", "memory");
}

/* startvu, stopvu: the VU's reset or force break, and its VIF's */
static void vu(const u8 *p, int start) {
  u32 vpu = pko_be32(p + PKO_HDR);
  if (vpu > 1)
    return;
  pko_log(0, "%s VU%u", start ? "startvu" : "stopvu", vpu);
  fbrst((start ? 2u : 1u) << (vpu * 8));
  MX_R32(vpu ? 0x10003C10u : 0x10003810u) = start ? 8 : 2;
}

int pko_serve(const u8 *p, u32 len) {
  const u8 *end = p + len;
  if (len < PKO_HDR + 3)
    return 0;
  u32 cmd = pko_be32(p);
  switch (cmd) {
  case PKO_DUMP_REG:
    dump_reg(p, end);
    return 1;
  case PKO_DUMP_MEM:
    dump_mem(p, end);
    return 1;
  case PKO_WRITE_MEM:
    write_mem(p, end);
    return 1;
  case PKO_GSEXEC_CMD:
    gs_exec(p, end);
    return 1;
  case PKO_START_VU:
  case PKO_STOP_VU:
    vu(p, cmd == PKO_START_VU);
    return 1;
  }
  return 0;
}

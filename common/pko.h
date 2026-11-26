#ifndef MXLINK_PKO_H
#define MXLINK_PKO_H

/* ps2client's commands (ps2link's protocol, iop/hostlink.h), shared by both
   EE sides of mxlink: the app (ee/, an MXOS service) and the standalone
   loader (standalone/, on the BIOS). The packet as ps2link.irx passes it on:
   cmd (4 bytes), len (2), then the fields, packed and big-endian.

   pko.c serves the commands that only read or write the machine (dumpreg,
   dumpmem, writemem, gsexec, startvu, stopvu) and checks execee's
   arguments; each side serves execee, reset and the IOP's exception itself,
   and gives the functions of "the side" below. */

#include <mx/types.h>

#define PKO_RESET_CMD 0xbabe0201u
#define PKO_EXECEE_CMD 0xbabe0203u
#define PKO_SCRDUMP_CMD 0xbabe0205u
#define PKO_NETDUMP_CMD 0xbabe0206u
#define PKO_DUMP_MEM 0xbabe0207u
#define PKO_START_VU 0xbabe0208u
#define PKO_STOP_VU 0xbabe0209u
#define PKO_DUMP_REG 0xbabe020au
#define PKO_GSEXEC_CMD 0xbabe020bu
#define PKO_WRITE_MEM 0xbabe020cu
#define PKO_IOPEXCEP_CMD 0xbabe020du
#define PKO_MAX_PATH 256

/* mxlink's version, of both sides */
#define MXLINK_VERSION "0.2"

/* Which side serves the host, for ps2client's status (link=, kernel=,
   mxlink=): told to ps2link.irx (iop/cmdHandler.c). The standalone loader
   tells it before each status record (an IOP reset loses it). The app does
   not (a bind of a service beside a program did not return under kernel
   49): ps2link.irx takes a status record without it as the kernel's, mx OS,
   its version not known until the kernel tells it. 0, -1 when the IOP did
   not take it. */
#define PKO_LINK_MXOS 1
#define PKO_LINK_STANDALONE 2
int pko_link_send(u32 kind, u32 kernel_version);
#define PKO_HDR 6

static inline u32 pko_be32(const u8 *p) {
  return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}
static inline u16 pko_be16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }

/* The packet p of len bytes: a command pko.c serves is served, and 1
   returned; 0 for the others (execee, reset, the IOP's exception, unknown
   ones), which the caller serves. */
int pko_serve(const u8 *p, u32 len);

/* execee's arguments: argc, then argc strings, each with its 0. *args and
   *args_len are them; 0, or -1 when they are broken (reported). */
int pko_execee_args(const u8 *p, u32 len, int *argc, const char **args, u32 *args_len);

/* ---- the side's (ee/main.c, standalone/cmd.c) ---------------------------- */

/* A line for the log: the kernel's log (the app), the screen and the debug
   output (standalone). bad: an error (red on the screen). */
void pko_log(int bad, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* May a command use the IOP's file server now (host: files)? 0 yes; -1 no,
   reported: a program has it (standalone), a program other than the shell
   is in front (the app; the shell is ended). */
int pko_files_free(const char *what);
/* The EE's physical memory: 0, -1 when the side cannot. */
int pko_mem_read(u32 phys, void *to, u32 n);
int pko_mem_write(u32 phys, const void *from, u32 n);
/* after the writes of a writemem: the caches */
void pko_mem_written(void);

#endif

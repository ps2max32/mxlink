/* The IOP's threads, for the host (ps2client iopthreads): answered by this
   module alone, as the status (PKO_THREADS_CMD, UDP back to the sender), so
   it also works while the EE or another IOP module hangs. Each thread: its
   state, what it waits for, its priority, and where it is: its entry, its
   saved pc and ra, and return addresses found on its stack above its saved
   sp (each as module+offset, from loadcore's module list). The threads come
   from thbase's GetThreadmanIdList, looked up in its table (an import
   would keep this module from loading on a ROM without it). Without it (ROM
   2.20 has none) they are found in IOP memory: 8 bytes into a thread is
   threadman's tag 0x7f01 and its id (ROM 2.20; ps2sdk's threadman has them
   first), and its handle is its address << 5 | id << 1 | 1 (checked first
   with this thread's own); each found is taken
   only if iReferThreadStatus knows it and its stack and priority make
   sense. */
#include <types.h>
#include <intrman.h>
#include <loadcore.h>
#include <stdio.h>
#include <sysclib.h>
#include <thbase.h>
#include "ps2ip.h"
#include "hostlink.h"

#define MAX_THREADS 64
#define TEXT 1200

static struct {
    unsigned int cmd;
    unsigned short len;
    unsigned int next; /* the next thread's index, 0: the last packet */
    char text[TEXT];
} __attribute__((packed)) rly;

typedef int idlist_fn(int type, int *buf, int size, int *count);

static idlist_fn *idlist(void)
{
    static iop_library_t lib;
    static void **table;
    if (!table) {
        memset(&lib, 0, sizeof(lib));
        lib.version = 0x101;
        memcpy(lib.name, "thbase\0\0", 8);
        table = QueryLibraryEntryTable(&lib);
    }
    if (!table)
        return 0;
    for (int i = 0; i <= 47; i++)
        if (!table[i])
            return 0; /* the table ends before GetThreadmanIdList */
    return (idlist_fn *)table[47];
}

/* "module+offset" of an address in a module's text, else the address */
static void where(char *s, unsigned int a)
{
    lc_internals_t *lc = GetLoadcoreInternalData();
    for (ModuleInfo_t *m = lc ? lc->image_info : 0; m; m = m->next)
        if (a >= m->text_start && a < m->text_start + m->text_size) {
            sprintf(s, "%s+%x", m->name ? m->name : "?", (unsigned int)(a - m->text_start));
            return;
        }
    sprintf(s, "%08x", a);
}

static int in_text(unsigned int a)
{
    lc_internals_t *lc = GetLoadcoreInternalData();
    if (a & 3)
        return 0;
    for (ModuleInfo_t *m = lc ? lc->image_info : 0; m; m = m->next)
        if (a >= m->text_start + 8 && a < m->text_start + m->text_size) {
            unsigned int op = ((unsigned int *)a)[-2]; /* the call before the return address */
            return (op >> 26) == 3 /* jal */ || ((op >> 26) == 0 && (op & 0x3f) == 9) /* jalr */;
        }
    return 0;
}

static const char *state(int s)
{
    switch (s) {
        case THS_RUN: return "run";
        case THS_READY: return "ready";
        case THS_WAIT: return "wait";
        case THS_SUSPEND: return "susp";
        case THS_WAITSUSPEND: return "waitsusp";
        case THS_DORMANT: return "dormant";
    }
    return "?";
}

static const char *waits(int w)
{
    static const char *const n[8] = {"-", "sleep", "delay", "sema", "evflag", "mbox", "vpl", "fpl"};
    return w >= 0 && w < 8 ? n[w] : "?";
}

/* one thread's lines, into s (room bytes): the length */
static int thread_lines(int tid, char *s, int room)
{
    iop_thread_info_t info;
    int st, n;
    unsigned int pc = 0, ra = 0, sp = 0;
    char e[48], p[48], r[48];

    CpuSuspendIntr(&st);
    int ok = iReferThreadStatus(tid, &info) >= 0;
    if (ok && info.regContext) {
        unsigned int *c = (unsigned int *)info.regContext;
        unsigned int lo = (unsigned int)info.stack, hi = lo + (unsigned int)info.stackSize;
        if ((unsigned int)c >= lo && (unsigned int)c < hi)
            sp = c[29], ra = c[31], pc = c[35]; /* intrman's saved registers */
    }
    CpuResumeIntr(st);
    if (!ok || room < 200)
        return 0;
    where(e, (unsigned int)info.entry);
    where(p, pc);
    where(r, ra);
    n = sprintf(s, "thread %08x %s prio %d wait %s %x entry %s pc %s ra %s sp %08x\n", tid,
                state(info.status), info.currentPriority, waits(info.waitType), info.waitId, e, p, r, sp);
    /* return addresses on its stack, from its saved sp up (outward) */
    unsigned int lo = (unsigned int)info.stack, hi = lo + (unsigned int)info.stackSize;
    if (sp >= lo && sp < hi) {
        int k = 0;
        n += sprintf(s + n, "  calls:");
        for (unsigned int a = sp; a + 4 <= hi && k < 6 && n < room - 60; a += 4) {
            unsigned int v = *(unsigned int *)a;
            if (in_text(v)) {
                where(e, v);
                n += sprintf(s + n, " %s", e);
                k++;
            }
        }
        n += sprintf(s + n, "\n");
    }
    return n;
}

/* the threads by a search of IOP memory: their handles, how many */
static int search(int *ids, int max)
{
    unsigned int me = GetThreadId(), n = 0;
    const unsigned short *t = (const unsigned short *)(((me >> 7) << 2) + 8);
    if (t[0] != 0x7f01 || ((me >> 1) & 0x3f) != (t[1] & 0x3f))
        return -1; /* not the handles this knows */
    for (unsigned int a = 0x1008; a < 0x200000 && (int)n < max; a += 4) {
        const unsigned short *h = (const unsigned short *)a;
        if (h[0] != 0x7f01)
            continue;
        int tid = (int)((a - 8) << 5 | (h[1] & 0x3f) << 1 | 1);
        iop_thread_info_t info;
        int st;
        CpuSuspendIntr(&st);
        int ok = iReferThreadStatus(tid, &info) >= 0;
        CpuResumeIntr(st);
        unsigned int lo = (unsigned int)info.stack;
        if (ok && lo < 0x200000 && info.stackSize > 0 && info.stackSize <= 0x40000 &&
            info.currentPriority > 0 && info.currentPriority < 128)
            ids[n++] = tid;
    }
    return (int)n;
}

/* PKO_THREADS_CMD: from thread index `from` on, as many as fit */
void pkoThreads(int sock, struct sockaddr_in *to, int tolen, unsigned int from)
{
    static int ids[MAX_THREADS];
    int count = 0, n = 0;
    unsigned int i = from;
    idlist_fn *f = idlist();

    rly.cmd = htonl(PKO_THREADS_RLY);
    rly.next = 0;
    {
        int got = f ? f(1 /* TMID_Thread */, ids, MAX_THREADS, &count) : search(ids, MAX_THREADS);
        if (!f)
            count = got;
        if (got < 0)
            n = sprintf(rly.text, f ? "GetThreadmanIdList: %d\n" : "threads: handles not as expected (%d)\n", got);
        else {
            if (from == 0)
                n = sprintf(rly.text, "%d threads\n", count);
            for (; (int)i < got; i++) {
                char one[600];
                int k = thread_lines(ids[i], one, sizeof(one));
                if (n + k >= TEXT - 1) {
                    rly.next = htonl(i);
                    break;
                }
                memcpy(rly.text + n, one, k);
                n += k;
            }
        }
    }
    rly.text[n] = 0;
    rly.len = htons(4 + 2 + 4 + n + 1);
    sendto(sock, &rly, 4 + 2 + 4 + n + 1, 0, (struct sockaddr *)to, tolen);
}

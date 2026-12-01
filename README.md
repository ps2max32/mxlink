# mxlink

The host link of mx OS on the PS2: ps2link's protocol, so `ps2client` and the
scripts around it work as with ps2link: `execee`, `reset`, `host:` files, the
console, and `status`.

It comes in two forms with the same IOP module and the same commands
(`common/pko.c`): the app, a service of mx OS (below), and a standalone
loader on the BIOS, as ps2link is (`standalone/`, below), for the programs
the kernel does not run.

This repo holds its IOP module, `ps2link.irx` (`iop/`, see
`iop/README.md`), which the kernel ([mxos](https://github.com/ps2max32/mxos))
loads at the boot from `mc0:/MXOS`, and its EE side as an app, a service beside
the games (`ee/`, step 2e of the mx OS plan, maxsdk's `docs/mx-os-apps-plan.md`).
The app serves ps2client's commands; the kernel keeps the reset and the IOP's
exception (`ee/cmd.c` there), and serves everything while the app is not running.
```
make      # build/apps/mxlink/ps2link.irx, mxlink.elf (the app) and standalone/
```

With maxsdk's IOP toolchain (`libs/maxsdk/iop/iop.mk`): the feature clang
for `mipsel-none-irx`, linked by `ld.lld --irx`, and ps2sdk's IOP headers
(`PS2MAX_IOP_SDK`).

## The app (ee/, mx OS step 2e-4)

`ee/main.c` is mxlink's EE side as an app: a service beside every program in front
(`mx_proc_service`), on the kernel's general interface only (mx-kernel 20). It is a text
service: what it says goes to the kernel's log, for the shell to show as its console, and
it has no screen of its own. Built as `build/apps/mxlink/mxlink.elf`; on the card it is
`mc0:/MXOS/MXLINK.ELF`, which `mc0:/MXOS/SERVICES.CFG` names, so the kernel starts it at
the boot and the shell after it (`make -C apps/mxos shell` puts both into the card's files).

- ps2client's commands, which the kernel passes on to the port of the host link's IOP
  channel (`MX_IOP_CHANNEL_HOST`): `execee`, `dumpreg` (ps2client's ping), and from mx-kernel
  21 `dumpmem` and `writemem` (physical memory, `mx_phys_read`, `mx_phys_write`), `gsexec`,
  `startvu` and `stopvu`. For them the shell in front ends (the text screen after it until a
  reset); another program in front refuses them. ps2link.irx still sends them to the kernel by
  SIF DMA;
- the kernel's events: the end of the host's program, with the runner's end marker (after the
  end of the last process it left, with the program's own status);
- its port `mxlink`: requests from other processes (`status`);
- the log, read as the host's console will be.

A program that takes all memory (no core heap of its own) ends the app, and one on the BIOS's
threads restarts the kernel: the kernel serves the host until the app is back after it.
Started by the host (`execee host:mxlink.elf marker`), the app prints the end marker once it
is the service. With an older kernel (18, 19) it becomes a service that does nothing, so that
the shell comes. `ee/tests/status.c` (`mxlink-status.elf`) runs in front of it. On PCSX2 (no
host link there; `test-stop [program]` ends the shell in front after 3 s, as for a command,
and starts the program then):

    MXSERVICE="host:mxlink.elf" MXLOAD="host:mxlink-status.elf" run.sh <the emu kernel>
    MXSERVICE="host:mxlink.elf test-stop" MXLOAD="host:MXSHELL.ELF console" run.sh <the emu kernel>


## Standalone (standalone/)

mx OS's kernel runs MXOS programs only. `standalone/` is the host link as a loader of its own,
on the BIOS, as ps2link is: the same IOP module, ps2client's protocol and commands (`execee`,
`reset`, `status`, `dumpmem`, `writemem`, `dumpreg` and so ps2client's ping, `gsexec`,
`startvu`, `stopvu`, the IOP's exception), the console on ps2client and a status screen. Built
by `make` (or `make standalone`):

- `build/apps/mxlink/standalone/MXLINK/`: a folder for a memory card or USB drive, with
  `MXLINK.ELF` (at 0x94000, below the programs, as ps2link) and its IOP modules. Start it
  with mxboot (`BOOT.CFG`, or once) or any launcher. It loads its modules from its own folder,
  or else from `mc0:/MXOS/` (the kernel's, with the same modules).
- `build/apps/mxlink/standalone/mxlink-high.elf`: the same at 0x1E00000, for tests. Programs
  do not return to it, because it is in their memory.

`ps2client status` tells the two apart: `link=standalone mxlink=0.2` here, `link=mxos` on mx OS
(`kernel=N` once the kernel says its version). ps2link.irx (`iop/cmdHandler.c`, status reply
version 3) has it from `NPM_LINK`, which the standalone loader sends before each status record
(`common/pko.c`, `pko_link_send`); a status record without it is the kernel's. The app does not
send it: a bind to the IOP from a service beside a program did not return under kernel 49.

Its address: `IPCONFIG.DAT` next to its ELF (`<address> <mask> <gateway>`, as ps2link), else
the kernel's settings (`net.ip`, `net.mask`, `net.gw` in `mc0:/MXOS/SETTINGS.DAT`), else
`mc0:/MXOS/IPCONFIG.DAT`, else 192.168.1.10.

What `execee` starts, by what the ELF is:

| ELF | How |
|---|---|
| a standalone program (libmx, `MX_TARGET=standalone`), a ps2sdk program | loaded and started in a thread of its own; it returns to mxlink when it ends (libmx's `mx_exit`, the BIOS's `Exit`), without a reboot, the IOP and network kept when it did not change them; the end marker for the host's runner; `mx_loader_launch` starts the next |
| a loader (a segment below 1 MiB, such as ps2link) | loaded and started by ExecPS2: it takes the PS2 over |
| a kernel (all in the last MiB, such as `MXKERNEL.ELF`) | the same |
| an MXOS program (libmxk, its "MXK" note) | through the kernel: `mc0:/MXOS/MXKERNEL.ELF` (`make KERNEL_PATH=...`) by ExecPS2, with the program and its arguments after the kernel's path |

The kernel does not take a program from its arguments yet: for now an MXOS program
started this way boots the kernel (its shell), not the program. The way back from mx OS to
the standalone loader is a reset into mxboot: the kernel leaves the BIOS behind, so a BIOS
program cannot start from it.

The test on PCSX2 (`make standalone-emu`: `build/apps/mxlink/standalone-emu`) runs with
PCSX2's IOP and no network, and starts the programs `host:mxlink-list.txt` lists, one a line,
`<expected status> <path> [args]`, each after the one before returned; then the end marker,
its status the number that did not return as expected. `standalone/tests/ret.c`
(`mxlink-ret.elf`) ends as its arguments say (`ret N`, `exit N`, `launch <elf> ...`):

    0 host:mxlink-ret.elf ret 0
    5 host:mxlink-ret.elf exit 5
    7 host:mxlink-ret.elf launch host:mxlink-ret.elf ret 7
    127 host:nothere.elf

With the kernel for PCSX2 as `host:mxlink-kernel.elf` (apps/mxos `make emu`) a line may name an
MXOS program; the kernel then starts what `host:mxload.txt` says.

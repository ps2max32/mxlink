/* A standalone program (libmx) for mxlink standalone's test (make emu):
   how it ends is its arguments' choice.

     ret N            main returns N (mx_exit: <mx/loader.h>'s ret)
     exit N           the BIOS's Exit (syscall 4), as a ps2sdk program ends:
                      mxlink's hook (hook.S) turns it into the same return
     launch <elf> ..  mx_loader_launch: that program after this one */

#include <mx/bios.h>
#include <mx/debug.h>
#include <mx/loader.h>
#include <mx/string.h>

static int num(const char *s) {
  int n = 0;
  while (*s >= '0' && *s <= '9')
    n = n * 10 + (*s++ - '0');
  return n;
}

int main(int argc, char **argv) {
  mx_printf("ret: argc %d, argv[0] %s, %s\n", argc, argc > 0 ? argv[0] : "-",
            mx_loader_mxload() ? "mxlink's block" : "ps2link's block");
  if (argc >= 3 && !strcmp(argv[1], "ret"))
    return num(argv[2]);
  if (argc >= 3 && !strcmp(argv[1], "exit")) {
    mx_bios_exit(num(argv[2]));
    mx_printf("ret: the BIOS's Exit returned\n");
    return 99;
  }
  if (argc >= 3 && !strcmp(argv[1], "launch")) {
    static char args[256];
    u32 n = 0;
    for (int i = 2; i < argc; i++) {
      u32 l = strlen(argv[i]) + 1;
      if (n + l > sizeof args)
        break;
      memcpy(args + n, argv[i], l);
      n += l;
    }
    int r = mx_loader_launch(argc - 2, args, n, 0);
    mx_printf("ret: mx_loader_launch returned %d\n", r);
    return 98;
  }
  mx_printf("ret: usage: ret N | exit N | launch <elf> [args]\n");
  return 97;
}

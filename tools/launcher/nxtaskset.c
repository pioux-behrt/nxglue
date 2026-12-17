/* nxtaskset: "nxtaskset -c LIST cmd args..." pins the process to the CPU list, then execs cmd.
 * Stand-in for taskset(1) on images that lack it (Batocera), so launchers need no scripting runtime.
 * LIST: comma separated cpus or ranges ("0-3,6"). Only the -c form is supported. */
#define _GNU_SOURCE
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
  if (argc < 4 || strcmp(argv[1], "-c") != 0) {
    fprintf(stderr, "usage: nxtaskset -c LIST cmd [args...]\n");
    return 2;
  }
  cpu_set_t set;
  CPU_ZERO(&set);
  char *list = strdup(argv[2]), *save = NULL;
  for (char *tok = strtok_r(list, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
    char *end;
    long a = strtol(tok, &end, 10), b = a;
    if (end == tok) goto bad;
    if (*end == 0x2d) { char *e2; b = strtol(end + 1, &e2, 10); if (e2 == end + 1 || *e2) goto bad; }
    else if (*end) goto bad;
    if (a < 0 || b < a || b >= CPU_SETSIZE) goto bad;
    for (long c = a; c <= b; c++) CPU_SET((int)c, &set);
  }
  if (CPU_COUNT(&set) == 0) goto bad;
  if (sched_setaffinity(0, sizeof set, &set) != 0) { perror("nxtaskset: sched_setaffinity"); return 1; }
  execvp(argv[3], argv + 3);
  perror("nxtaskset: exec");
  return 127;
bad:
  fprintf(stderr, "nxtaskset: bad cpu list \"%s\"\n", argv[2]);
  return 2;
}

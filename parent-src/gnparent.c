/* Native parent of the x86-64 processes of a hybrid launch (child subreaper); shipped as app/src/main/jniLibs/arm64-v8a/libgnparent.so.
 * Build: $NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android28-clang -Wall -Wextra -O2 -Wl,-z,max-page-size=16384 \
 *   -o app/src/main/jniLibs/arm64-v8a/libgnparent.so app/src/main/cpp/gnparent/gnparent.c (NDK 27.3.13750724) */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: libgnparent.so 0|1 command [args...]\n");
    return 2;
  }
  if (prctl(PR_SET_CHILD_SUBREAPER, atoi(argv[1]), 0, 0, 0) < 0) {
    perror("PR_SET_CHILD_SUBREAPER");
    return 1;
  }
  pid_t child = fork();
  if (child < 0) {
    perror("fork");
    return 1;
  }
  if (child == 0) {
    execvp(argv[2], argv + 2);
    perror("execvp");
    _exit(127);
  }
  fprintf(stderr, "parent=%d child=%d subreaper=%s\n", getpid(), child, argv[1]);
  int status;
  while (waitpid(-1, &status, 0) >= 0 || errno == EINTR) {}
  return errno == ECHILD ? 0 : 1;
}

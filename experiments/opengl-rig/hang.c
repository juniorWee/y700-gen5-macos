// Blocks the check named in HANG for ever, to see whether baldur-gl-test copes.
#include <crt_externs.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
__attribute__((constructor)) static void hang(void) {
    const char *name = getenv("HANG"); int n = *_NSGetArgc(); char **v = *_NSGetArgv();
    for (int i = 1; name && i + 1 < n; ++i) if (!strcmp(v[i], "--check") && strstr(name, v[i + 1])) for (;;) pause();
}

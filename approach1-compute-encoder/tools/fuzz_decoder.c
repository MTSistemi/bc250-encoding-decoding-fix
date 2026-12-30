/* The decoders under a fuzzer: any bytes at all, through the same harness that
 * the conformance tests use. Built and run by tools/fuzz_decoders.sh. */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

int harness_main(int argc, char **argv);

/* Three processors, whatever the machine has: the thread pools are built again
 * for every input, and on a large machine that is all the fuzzer would do. */
long sysconf(int name)
{
    if (name == _SC_NPROCESSORS_ONLN || name == _SC_NPROCESSORS_CONF) return 3;
    if (name == _SC_PAGESIZE) return 4096;
    return 200000;
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc; (void)argv;
    return freopen("/dev/null", "w", stdout) ? 0 : 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char name[64];
    snprintf(name, sizeof name, "/dev/shm/bc250-fuzz-%d", (int)getpid());
    FILE *f = fopen(name, "wb");
    if (!f) return 0;
    fwrite(data, 1, size, f);
    fclose(f);
    char *argv[] = { "fuzz", name, "/dev/null", NULL };
    harness_main(3, argv);
    unlink(name);
    return 0;
}

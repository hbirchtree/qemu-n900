/*
 * The same as on_chip.c, with the interpreter in qemu/hw/arm/sgx530_usse.c.
 * chip.py builds it.
 */
#include "qemu/osdep.h"
#include "sgx530_usse.h"

#define MAX_WORDS 50

static uint32_t code[MAX_WORDS * 2 + 2];

static const uint32_t *fetch(void *opaque, uint32_t addr)
{
    return addr / 4 < MAX_WORDS * 2 ? code + addr / 4 : NULL;
}

int main(void)
{
    static char line[MAX_WORDS * 20];
    UsseState *s = g_new0(UsseState, 1);

    usse_init(s);
    while (fgets(line, sizeof(line), stdin)) {
        UsseProgram p = { 0 };
        int count = 0;

        memset(code, 0, sizeof(code));
        for (char *word = strtok(line, " \n"); word && count < MAX_WORDS * 2;
             word = strtok(NULL, " \n")) {
            uint64_t v = strtoull(word, NULL, 16);

            code[count++] = v;
            code[count++] = v >> 32;
        }
        usse_decode(&p, 0, 0, 0, fetch, NULL);
        usse_start(s);
        usse_run(s, &p);
        printf("%08x\n", s->o[0][0]);
        g_free(p.insns);
    }
    return 0;
}

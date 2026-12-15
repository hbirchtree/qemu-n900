/* A program that succeeds: replaces tools that talk to the real GPU */
asm(".globl _start\n_start: mov r0, #0\n mov r7, #1\n svc #0\n");

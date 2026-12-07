; crt0.asm - "C runtime zero": the first code a C program runs.
; The kernel jumps to _start with rsp pointing at argc, followed by the
; argv[] pointers (System V layout). We call main(argc, argv) and hand its
; return value to exit(), so `return 7;` becomes exit code 7.
bits 64
section .text
global _start
extern main
extern exit

_start:
    xor rbp, rbp            ; end of the frame-pointer chain (for debuggers)
    mov rdi, [rsp]          ; argc
    lea rsi, [rsp + 8]      ; argv; the arrar right after argc
    and rsp, -16            ; the ABI wants rsp 16-byte aligned before a call
    call main
    mov edi, eax            ; main's return value ...
    call exit               ; ... becomes the exit code (exit never returns)
.hang:
    jmp .hang
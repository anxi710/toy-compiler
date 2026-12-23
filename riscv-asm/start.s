  .text
  .globl _start
_start:
  call main0
  li a7, 93  # Linux exit, with main0's return value in a0
  ecall

.section .rodata
.global diskboot_code
.global diskboot_code_end
.balign 4
diskboot_code:
.incbin "kernel/boot/diskboot.bin"
diskboot_code_end:

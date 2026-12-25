/* The boot code of a disk tOS is installed on (BIOS). tFS leaves its first block (4 KB) alone, and this is in it:
 *
 *   sector 0      the master boot record: loads the seven sectors behind it. Its partition table has one entry, for the whole of the file system.
 *   sectors 1-6   finds the memory, reads the system files and the kernel, and starts the kernel as GRUB does (Multiboot 1)
 *   sector 7      what to read, written by kernel/core/diskboot.c:
 *                 0 "tOSBOOT1", 8 load address, 12 initrd bytes, 16 kernel bytes, 20 blocks in all, 24 sum of their 32-bit words,
 *                 28 list blocks, 32 build, 36.. the numbers of the list blocks, 508 minus the sum of the words before it
 *
 * A block is 4 KB. A list block holds up to 512 pairs (first block, how many), in the order they are read: the initrd's blocks, then the kernel's. The
 * file system itself is not looked at: diskboot.c wrote down where the two files lie. */
.set LOAD, 0x7C00
.set REC, LOAD + 7 * 512
.set MBI, 0x9000
.set MODS, 0x9100
.set MMAP, 0x9200
.set LIST, 0xA000
.set BUFSEG, 0x2000
.set BUF, 0x20000

.code16
.text
.global _start
_start:
    jmp 1f
    nop
1:  cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $LOAD, %sp
    sti
    cld
    ljmp $0, $2f
2:  movb %dl, drive
    movb $0x41, %ah                 /* reading by block number: every BIOS since the nineties */
    movw $0x55AA, %bx
    int $0x13
    movw $msg_old, %si
    jc fail
    cmpw $0xAA55, %bx
    jne fail
    movw $8, dap_count              /* the whole block, to a page of its own, and from there behind this sector */
    movw $BUFSEG, dap_seg
    call read
    movw $BUFSEG, %ax
    movw %ax, %ds
    movw $512, %si
    movw $LOAD + 512, %di
    movw $7 * 128, %cx
    rep movsl
    movw %cx, %ds
    jmp stage2

/* Reads what dap says; tries three times. The place it goes to always begins at a page (4 KB), so no disk's controller has to be given a page in
 * parts. */
read:
    pushal
    movw $3, %bp
1:  movb $0x42, %ah
    movb drive, %dl
    movw $dap, %si
    int $0x13
    jnc 2f
    xorw %ax, %ax
    movb drive, %dl
    int $0x13
    decw %bp
    jnz 1b
    movw $msg_read, %si
    jmp fail
2:  popal
    ret

/* says what is wrong (at si) and stops */
fail:
    pushw %si
    movw $msg_tos, %si
    call print
    popw %si
    call print
1:  hlt
    jmp 1b
print:
    lodsb
    testb %al, %al
    jz 1f
    movb $0x0E, %ah
    movw $7, %bx
    int $0x10
    jmp print
1:  ret

.balign 4
dap:        .byte 16, 0
dap_count:  .word 0
dap_off:    .word 0
dap_seg:    .word 0
dap_lba:    .long 0, 0
drive:      .byte 0
msg_tos:    .asciz "\r\ntOS: "
msg_old:    .asciz "this BIOS cannot read the disk."
msg_read:   .asciz "the disk could not be read."

.org 440                            /* the disk's signature, the partition table (diskboot.c fills it in) */
.org 510
.word 0xAA55

/* ------------------------------------------------------------------ sector 1 */
stage2:
    movw $msg_rec, %si
    cmpl $0x42534F74, REC           /* "tOSB" */
    jne fail
    cmpl $0x31544F4F, REC + 4       /* "OOT1" */
    jne fail
    xorl %eax, %eax
    movw $REC, %si
    movw $128, %cx
1:  addl (%si), %eax
    addw $4, %si
    loop 1b
    testl %eax, %eax
    movw $msg_rec, %si
    jnz fail

    movw $0x2401, %ax               /* memory above 1 MB, all of it (A20) */
    int $0x15
    inb $0x92, %al
    testb $2, %al
    jnz 1f
    orb $2, %al
    andb $0xFE, %al
    outb %al, $0x92
1:
    /* the memory map, as Multiboot wants it: each entry after its size */
    xorl %ebx, %ebx
    movw $MMAP, %di
1:  movl $0xE820, %eax
    movl $0x534D4150, %edx
    movl $20, %ecx
    pushw %di
    addw $4, %di
    int $0x15
    popw %di
    jc 3f
    cmpl $0x534D4150, %eax
    jne 3f
    movl $20, (%di)
    /* usable, begins at or below 1 MB and goes on past it: that is the main memory */
    cmpl $1, 20(%di)
    jne 2f
    cmpl $0, 8(%di)
    jne 2f
    movl 4(%di), %eax
    cmpl $0x100000, %eax
    ja 2f
    addl 12(%di), %eax
    jnc 4f
    movl $0xFFFFF000, %eax
4:  cmpl $0x100000, %eax
    jbe 2f
    subl $0x100000, %eax
    shrl $10, %eax
    movl %eax, MBI + 8
2:  addw $24, %di
    testl %ebx, %ebx
    jz 3f
    cmpw $MMAP + 60 * 24, %di
    jb 1b
3:  subw $MMAP, %di
    movzwl %di, %edi
    movl %edi, MBI + 44
    movw $msg_mem, %si
    testl %edi, %edi
    jz fail
    movl $(1 | 8 | 64), MBI          /* memory, modules, memory map */
    movl $640, MBI + 4
    movl $1, MBI + 20
    movl $MODS, MBI + 24
    movl $MMAP, MBI + 48
    movl REC + 8, %eax
    movl %eax, MODS
    movl %eax, dest
    addl REC + 12, %eax
    movl %eax, MODS + 4
    movl $0, MODS + 8
    movl $0, MODS + 12
    /* there must be room for it */
    movl REC + 20, %eax
    shll $12, %eax
    addl REC + 8, %eax
    shrl $10, %eax
    subl $1024, %eax
    movw $msg_small, %si
    cmpl MBI + 8, %eax
    ja fail

    movl REC + 20, %eax
    movl %eax, blocks
    movw $REC + 36, list_at
next_list:
    movw list_at, %si
    movl (%si), %eax
    addw $4, list_at
    movw $8, dap_count
    movw $LIST, dap_off
    movw $0, dap_seg
    call set_lba
    call read
    movw $LIST, pair_at
next_pair:
    cmpw $LIST + 4096, pair_at
    jae next_list
    movw pair_at, %si
    movl (%si), %eax
    movl 4(%si), %ecx
    addw $8, pair_at
    movl %eax, cur
    movl %ecx, left
    movw $msg_rec, %si
    testl %ecx, %ecx
    jz fail2
more:
    movl left, %ecx
    cmpl $8, %ecx                   /* 32 KB at a time */
    jbe 1f
    movl $8, %ecx
1:  movl %ecx, now
    movw %cx, %ax
    shlw $3, %ax
    movw %ax, dap_count
    movw $0, dap_off
    movw $BUFSEG, dap_seg
    movl cur, %eax
    call set_lba
    call read
    call up
    movl now, %ecx
    addl %ecx, cur
    subl %ecx, blocks
    jz loaded
    subl %ecx, left
    jnz more
    jmp next_pair
fail2:
    jmp fail

/* block eax -> dap_lba */
set_lba:
    movl %eax, %edx
    shll $3, %eax
    shrl $29, %edx
    movl %eax, dap_lba
    movl %edx, dap_lba + 4
    ret

/* the `now` blocks in the buffer go to their place above 1 MB, by way of protected mode */
up:
    cli
    lgdt gdtr
    movl %cr0, %eax
    orb $1, %al
    movl %eax, %cr0
    ljmp $0x08, $1f
.code32
1:  movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movl $BUF, %esi
    movl dest, %edi
    movl now, %ecx
    shll $10, %ecx
    movl sum, %edx
2:  lodsl
    addl %eax, %edx
    stosl
    decl %ecx
    jnz 2b
    movl %edx, sum
    movl %edi, dest
    ljmp $0x18, $3f
.code16
3:  movw $0x20, %ax
    movw %ax, %ds
    movw %ax, %es
    movl %cr0, %eax
    andb $0xFE, %al
    movl %eax, %cr0
    ljmp $0, $4f
4:  xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    sti
    ret

loaded:
    movl sum, %eax
    movw $msg_sum, %si
    cmpl REC + 24, %eax
    jne fail2
    cli
    lgdt gdtr
    movl %cr0, %eax
    orb $1, %al
    movl %eax, %cr0
    ljmp $0x08, $1f
.code32
1:  movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movl $LOAD, %esp
    /* the kernel (a 32-bit ELF file) is behind the initrd, at the next block; diskboot.c has looked at it, so only its parts are taken from it */
    movl REC + 12, %ebp
    addl $4095, %ebp
    andl $~4095, %ebp
    addl REC + 8, %ebp
    movl 28(%ebp), %ebx
    addl %ebp, %ebx
    movzwl 44(%ebp), %edx
2:  testl %edx, %edx
    jz 4f
    cmpl $1, (%ebx)
    jne 3f
    movl 4(%ebx), %esi
    addl %ebp, %esi
    movl 12(%ebx), %edi
    movl 16(%ebx), %ecx
    movl %ecx, %eax
    shrl $2, %ecx
    rep movsl
    movl %eax, %ecx
    andl $3, %ecx
    rep movsb
    movl 20(%ebx), %ecx
    subl %eax, %ecx
    xorl %eax, %eax
    pushl %ecx
    shrl $2, %ecx
    rep stosl
    popl %ecx
    andl $3, %ecx
    rep stosb
3:  movzwl 42(%ebp), %eax
    addl %eax, %ebx
    decl %edx
    jmp 2b
4:  movl 24(%ebp), %ecx
    movl $0x2BADB002, %eax
    movl $MBI, %ebx
    jmp *%ecx

.balign 8
gdt:    .quad 0
        .quad 0x00CF9A000000FFFF    /* 08: 32-bit code */
        .quad 0x00CF92000000FFFF    /* 10: data, all of memory */
        .quad 0x00009A000000FFFF    /* 18: 16-bit code */
        .quad 0x000092000000FFFF    /* 20: 16-bit data */
gdtr:   .word 39
        .long gdt
dest:   .long 0
sum:    .long 0
blocks: .long 0
cur:    .long 0
left:   .long 0
now:    .long 0
list_at: .word 0
pair_at: .word 0
msg_rec:   .asciz "the boot record is damaged. Start from the tOS disc."
msg_mem:   .asciz "the BIOS does not tell how much memory there is."
msg_small: .asciz "there is too little memory."
msg_sum:   .asciz "the system files are damaged. Start from the tOS disc."
.org 7 * 512

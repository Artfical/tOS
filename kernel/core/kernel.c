#define TOS_DISKTEST 1
#include "terminal.h"
#include "serial.h"
#include "gdt.h"
#include "linux_abi.h"
#include "idt.h"
#include "isr.h"
#include "irq.h"
#include "debugmon.h"
#include "keyboard.h"
#include "memory.h"
#include "paging.h"
#include "tss.h"
#include "usermode.h"
#include "fs.h"
#include "ramfs.h"
#include "syscall.h"
#include "shell.h"
#include "gui.h"
#include "wm.h"
#include "multiboot2.h"
#include "version.h"
#include "klog.h"
#include "net.h"
#include "service.h"
#include "micropython.h"
#include "scheduler.h"
#include "vga_font.h"
#include "bootsplash.h"
#include "update.h"
#include "kexec.h"
#include "fsbridge.h"
#include "uihost.h"
void wm_gfx_set_session(int s);
#include "vfs.h"
#include "pcspkr.h"
#include "ramfs.h"
#include "tfsk.h"
#include "installer.h"
#include "udp.h"
#include "sysdirs.h"
#include "auth.h"
#include "fpu.h"
#include "proc.h"
#include "ata.h"
#include "io.h"
#include "ahci.h"
#include "nvme.h"
#include "usb_msd.h"
#include "blockdev.h"
#include "string.h"

#define MULTIBOOT_MAGIC 0x2BADB002

extern uint64_t isr_stub_table[];

static void busy_delay_ms(uint32_t ms)
{
    uint32_t needed = (uint32_t)((uint64_t)1193182 * ms / 1000);
    outb(0x43, 0x00);
    uint16_t start = inb(0x40);
    start |= inb(0x40) << 8;
    uint32_t elapsed = 0;
    uint16_t prev = start;
    while (elapsed < needed) {
        outb(0x43, 0x00);
        uint16_t curr = inb(0x40);
        curr |= inb(0x40) << 8;
        elapsed += (prev - curr) & 0xFFFF;
        prev = curr;
    }
}

static void show_boot_intro(void)
{
    static const char *logo[] = {
        "TTTTTTTTT  OOOOOOOOO  SSSSSSSSS",
        "    T     O         O S        ",
        "    T     O         O S        ",
        "    T     O         O SSSSSSSSS",
        "    T     O         O         S",
        "    T     O         O         S",
        "    T      OOOOOOOOO  SSSSSSSSS",
        0
    };

    terminal_setcolor(0x0B);
    terminal_clear();

    int row = 9;
    for (int i = 0; logo[i]; i++) {
        terminal_setpos(26, row++);
        terminal_writestring(logo[i]);
    }

    terminal_setpos(37, row + 1);
    terminal_setcolor(0x07);
    terminal_writestring("tOS");

    if (!bootsplash_active()) busy_delay_ms(2000);     /* the boot screen is showing instead */
    terminal_clear();
}

static void parse_multiboot2(uint32_t mb_info_addr, uint32_t *mem_upper, uint32_t *initrd_start, uint32_t *initrd_end)
{
    struct multiboot2_tag *tag = (struct multiboot2_tag *)P2V(mb_info_addr + 8);
    for (;;) {
        if (tag->type == 0) break;

        if (tag->type == MULTIBOOT2_TAG_TYPE_MMAP) {
            struct multiboot2_tag_mmap *mmap = (struct multiboot2_tag_mmap *)tag;
            struct multiboot2_mmap_entry *entry = mmap->entries;
            while ((uintptr_t)entry < (uintptr_t)tag + tag->size) {
                if (entry->type == 1 && entry->addr >= 0x100000000ULL) memory_note_high(entry->addr, entry->len);
                if (entry->type == 1 && entry->addr < 0x100000000ULL && entry->len > *mem_upper * 1024ULL) {
                    uint64_t end = entry->addr + entry->len;
                    if (end > *mem_upper * 1024ULL) {
                        *mem_upper = (uint32_t)(end / 1024);
                    }
                }
                entry = (struct multiboot2_mmap_entry *)((uintptr_t)entry + mmap->entry_size);
            }
        }

        if (tag->type == MULTIBOOT2_TAG_TYPE_MODULE) {
            struct multiboot2_tag_module *mod = (struct multiboot2_tag_module *)tag;
            *initrd_start = mod->mod_start;
            *initrd_end = mod->mod_end;
        }

        uint32_t padding = tag->size % 8 ? 8 - (tag->size % 8) : 0;
        tag = (struct multiboot2_tag *)((uintptr_t)tag + tag->size + padding);
    }
}

/* the kernel as a file, where the boot loader gave it as a second module: an installation puts it on the disk (update.c) */
static uint32_t kernel_file_start, kernel_file_end;

static void parse_multiboot1(uint32_t mb_info_addr, uint32_t *mem_upper, uint32_t *initrd_start, uint32_t *initrd_end)
{
    uint32_t *info = (uint32_t *)P2V(mb_info_addr);
    uint32_t flags = info[0];

    if (flags & (1 << 0)) {
        *mem_upper = info[2];
    }

    if (flags & (1 << 6)) {                       /* the memory map: what is above 4 GB */
        const uint8_t *e = (const uint8_t *)P2V(info[12]), *end = e + info[11];
        while (e + 24 <= end) {
            uint32_t size, type;
            uint64_t addr, len;
            memcpy(&size, e, 4); memcpy(&addr, e + 4, 8); memcpy(&len, e + 12, 8); memcpy(&type, e + 20, 4);
            if (type == 1 && addr >= 0x100000000ULL) memory_note_high(addr, len);
            e += size + 4;
        }
    }

    if (flags & (1 << 3)) {
        uint32_t mods_count = info[5];
        uint32_t mods_addr = info[6];
        if (mods_count > 0) {
            uint32_t *mod = (uint32_t *)P2V(mods_addr);
            *initrd_start = mod[0];
            *initrd_end = mod[1];
            if (mods_count > 1) { kernel_file_start = mod[4]; kernel_file_end = mod[5]; }      /* the disc gives the kernel's file too */
        }
    }
}

void kernel_main(uint32_t magic, uint32_t mb_info_addr)
{
    serial_init();
    terminal_init();
    klog_init();
    fpu_device_t fpu;
    if (fpu_init(&fpu) == 0) {
        serial_write(fpu.has_sse2 ? "[OK] FPU/SSE2 state enabled\n" : "[OK] FPU state enabled\n");
    } else {
        serial_write("[WARN] FPU unavailable\n");
    }
    bootsplash_begin();          /* the logo on white from here to the first question */
    serial_write(TOS_BOOT_STRING "\n");
    terminal_writestring(TOS_BOOT_STRING "\n");
    klog_write(TOS_BOOT_STRING "\n");

    gdt_init();
    terminal_writestring("[OK] GDT initialized\n");
    klog_write("[OK] GDT initialized\n");

    idt_init();
    terminal_writestring("[OK] IDT initialized\n");
    klog_write("[OK] IDT initialized\n");

    isr_init();
    for (int i = 0; i < 48; i++)
        idt_set_gate(i, isr_stub_table[i], GDT_KERNEL_CS, 0x8E);
    idt_set_gate(3, isr_stub_table[3], GDT_KERNEL_CS, 0xEE);          /* int3 from a program: a breakpoint (ptrace) */
    terminal_writestring("[OK] ISR handlers set\n");
    klog_write("[OK] ISR handlers set\n");

    irq_init();
    idt_set_gate(32, isr_stub_table[32], GDT_KERNEL_CS, 0x8E);
    idt_set_gate(33, isr_stub_table[33], GDT_KERNEL_CS, 0x8E);
    idt_set_gate(0x80, isr_stub_table[48], GDT_KERNEL_CS, 0xEE);
    terminal_writestring("[OK] IRQ handlers set\n");
    klog_write("[OK] IRQ handlers set\n");

    asm volatile("sti");

    /* Calibrate the TSC against real PIT ticks now, while IDT gate 32
     * still only fires on genuine hardware IRQ0 — scheduler_init()
     * later reinstalls that vector to also handle task_yield()'s
     * software self-yields, which would otherwise make calibration
     * count fake ticks too. See debugmon_calibrate_tsc(). */
    debugmon_calibrate_tsc();
    bootsplash_progress(5);

    {
        /* Temporary boot-time self-check: print the calibrated TSC
         * frequency, then busy-wait for 100 more *real* hardware ticks
         * (ground truth, still unambiguous — scheduler hasn't taken
         * over IDT gate 32 yet) and compare that ~1000ms against what
         * debugmon_uptime_ms()'s TSC arithmetic reports over the same
         * span. A silent calibration failure (falling back to the old
         * yield-driven fast clock, or bad tsc_per_ms) is otherwise
         * invisible except as network commands mysteriously failing
         * fast. */
        uint32_t tpm = debugmon_get_tsc_per_ms();
        uint32_t t0_ground = debugmon_get_tick_count();
        uint32_t t0_tsc = debugmon_uptime_ms();
        while (debugmon_get_tick_count() - t0_ground < 100) { }
        uint32_t t1_tsc = debugmon_uptime_ms();

        char line[96]; int lp = 0;
        char nb[12]; int ni;
        const char *p1 = "[DBG] tsc_per_ms=";
        while (*p1) line[lp++] = *p1++;
        ni = 11; nb[11] = 0; { uint32_t v = tpm; if (v==0) nb[--ni]='0'; else while (v>0 && ni>0){nb[--ni]='0'+v%10; v/=10;} }
        while (nb[ni]) line[lp++] = nb[ni++];
        const char *p2 = " ground_truth_ms=1000 tsc_measured_ms=";
        while (*p2) line[lp++] = *p2++;
        ni = 11; nb[11] = 0; { uint32_t v = t1_tsc - t0_tsc; if (v==0) nb[--ni]='0'; else while (v>0 && ni>0){nb[--ni]='0'+v%10; v/=10;} }
        while (nb[ni]) line[lp++] = nb[ni++];
        line[lp++] = '\n';
        line[lp] = '\0';
        terminal_writestring(line);
        klog_write(line);
    }

    pcspkr_init();

    show_boot_intro();

    uint32_t mem_upper = 0;
    uint32_t initrd_start = 0;
    uint32_t initrd_end = 0;

    if (magic == MULTIBOOT2_BOOTLOADER_MAGIC) {
        terminal_writestring("[OK] Booted with Multiboot2\n");
        klog_write("[OK] Booted with Multiboot2\n");
        parse_multiboot2(mb_info_addr, &mem_upper, &initrd_start, &initrd_end);
    } else if (magic == MULTIBOOT_MAGIC) {
        terminal_writestring("[OK] Booted with Multiboot1\n");
        klog_write("[OK] Booted with Multiboot1\n");
        parse_multiboot1(mb_info_addr, &mem_upper, &initrd_start, &initrd_end);
    } else {
        terminal_writestring("[WARN] Unknown bootloader\n");
        klog_write("[WARN] Unknown bootloader\n");
    }

    int have_initrd = (initrd_start && initrd_end > initrd_start);
    if (have_initrd) {
        terminal_writestring("[OK] Initrd module found\n");
        klog_write("[OK] Initrd module found\n");
    } else {
        terminal_writestring("[WARN] No initrd module found\n");
        klog_write("[WARN] No initrd module found\n");
    }

    if (mem_upper == 0) mem_upper = 32768;
    if (kernel_file_end <= kernel_file_start) kernel_file_start = kernel_file_end = 0;
    memory_init(mem_upper, !have_initrd ? kernel_file_end : kernel_file_end > initrd_end ? kernel_file_end : initrd_end);
    kexec_set_memory(640, mem_upper);

    paging_init();
    memory_high_init();
    if (have_initrd) bootsplash_set_initrd(initrd_start, initrd_end);
    if (have_initrd && kernel_file_end) update_boot_files(P2V(kernel_file_start), kernel_file_end - kernel_file_start, P2V(initrd_start), initrd_end - initrd_start);
    bootsplash_paging_ready();
    bootsplash_progress(8);
    tss_init();
    linux64_init();
    usermode_init();

    ramfs_init();
    bootsplash_progress(12);
    terminal_writestring("[OK] Ramfs initialized\n");
    klog_write("[OK] Ramfs initialized\n");

    /* Must run after ramfs_init() (the root inode and inode table don't
     * exist before that) and after memory_init() (file data is copied
     * in via malloc) — importing earlier, against an uninitialized
     * ramfs that ramfs_init() then resets, silently dropped every file
     * the initrd ever carried. */
    if (have_initrd) {
        ramfs_import_initrd(initrd_start, initrd_end - initrd_start);
    }

    vfs_init();
    bootsplash_progress(22);
    ramfs_mount_vfs();
    terminal_writestring("[OK] VFS initialized\n");
    klog_write("[OK] VFS initialized\n");

    blockdev_init();

    int ata_count = ata_init();
    bootsplash_progress(38);
    terminal_writestring("[OK] ATA initialized (");
    terminal_putchar('0' + ata_count);
    terminal_writestring(" devices)\n");
    klog_write("[OK] ATA initialized\n");
    for (int ai = 0; ai < ata_device_count; ai++) {
        if (ata_devices[ai].present)
            blockdev_register_ata(&ata_devices[ai]);
    }

    static ahci_hba_t ahci_hba_instance;
    if (ahci_init(&ahci_hba_instance) == 0) {
        terminal_writestring("[OK] AHCI initialized (");
        terminal_putchar('0' + ahci_hba_instance.port_count);
        terminal_writestring(" ports)\n");
        klog_write("[OK] AHCI initialized\n");
        for (int pi = 0; pi < AHCI_MAX_PORTS; pi++) {
            if (ahci_hba_instance.ports[pi])
                blockdev_register_ahci(&ahci_hba_instance, pi, ahci_hba_instance.sectors[pi]);
        }
#ifdef TOS_DISKTEST
        {
            static char diskbuf[512];
            for (int dp = 0; dp < AHCI_MAX_PORTS; dp++) {
                if (!ahci_hba_instance.ports[dp]) continue;
                memset(diskbuf, 0, sizeof(diskbuf));
                if (ahci_read(&ahci_hba_instance, dp, 0, 1, diskbuf) == 0) {
                    diskbuf[40] = '\0';
                    terminal_writestring("[DISKTEST] AHCI LBA0: ");
                    terminal_writestring(diskbuf);
                    terminal_writestring("\n");
                    klog_write("[DISKTEST] AHCI LBA0: ");
                    klog_write(diskbuf);
                    klog_write("\n");
                } else {
                    terminal_writestring("[DISKTEST] AHCI read FAILED\n");
                    klog_write("[DISKTEST] AHCI read FAILED\n");
                }
            }
        }
#endif
    } else {
        terminal_writestring("[INFO] No AHCI controller found\n");
        klog_write("[INFO] No AHCI controller found\n");
    }

    static nvme_device_t nvme_dev_instance;
    if (nvme_init(&nvme_dev_instance) == 0) {
        terminal_writestring("[OK] NVMe initialized\n");
        klog_write("[OK] NVMe initialized\n");
        blockdev_register_nvme(&nvme_dev_instance);
#ifdef TOS_DISKTEST
        {
            static char diskbuf[512];
            memset(diskbuf, 0, sizeof(diskbuf));
            if (nvme_read(&nvme_dev_instance, 0, 1, diskbuf) == 0) {
                diskbuf[40] = '\0';
                terminal_writestring("[DISKTEST] NVMe LBA0: ");
                terminal_writestring(diskbuf);
                terminal_writestring("\n");
                klog_write("[DISKTEST] NVMe LBA0: ");
                klog_write(diskbuf);
                klog_write("\n");
            } else {
                terminal_writestring("[DISKTEST] NVMe read FAILED\n");
                klog_write("[DISKTEST] NVMe read FAILED\n");
            }
        }
#endif
    } else {
        terminal_writestring("[INFO] No NVMe controller found\n");
        klog_write("[INFO] No NVMe controller found\n");
    }

    int scsi_count = scsi_init();
    if (scsi_count) {
        terminal_writestring("[OK] SCSI initialized (");
        terminal_putchar('0' + scsi_count);
        terminal_writestring(" disks)\n");
    }

    bootsplash_progress(55);
    static usb_msd_device_t usb_msd_instance;
    if (usb_msd_init(&usb_msd_instance) == 0) {
        terminal_writestring("[OK] USB mass storage initialized\n");
        klog_write("[OK] USB mass storage initialized\n");
        blockdev_register_usb(&usb_msd_instance);
#ifdef TOS_DISKTEST
        {
            static char diskbuf[512];
            memset(diskbuf, 0, sizeof(diskbuf));
            if (usb_msd_read(&usb_msd_instance, 0, 1, diskbuf) == 0) {
                diskbuf[40] = '\0';
                terminal_writestring("[DISKTEST] USB-MSD LBA0: ");
                terminal_writestring(diskbuf);
                terminal_writestring("\n");
                klog_write("[DISKTEST] USB-MSD LBA0: ");
                klog_write(diskbuf);
                klog_write("\n");
            } else {
                terminal_writestring("[DISKTEST] USB-MSD read FAILED\n");
                klog_write("[DISKTEST] USB-MSD read FAILED\n");
            }
        }
#endif
    } else {
        terminal_writestring("[INFO] No USB mass storage device found\n");
        klog_write("[INFO] No USB mass storage device found\n");
    }

    bootsplash_progress(68);
    static tfsk_t tfs_instance;
    if (installer_check_installed()) {
        terminal_writestring("[OK] tFS disk detected, mounting...\n");
        klog_write("[OK] tFS disk detected, mounting...\n");
        if (tfsk_probe_and_mount(&tfs_instance) == 0) {
            tfsk_mount_vfs(&tfs_instance, "/mnt");
            /* recorded on its block device, so Disk Utility and df see the startup disk */
            for (int i = 0; i < blockdev_count(); i++) {
                blockdev_t *bd = blockdev_get(i);
                if (bd && blockdev_ata(bd) == tfs_instance.dev && !bd->mounted) {
                    bd->mounted = 1;
                    strcpy(bd->mount_point, "/mnt");
                    strcpy(bd->fs_type, "tfsk");
                    bd->fs_ctx = &tfs_instance;
                }
            }
            terminal_writestring("[OK] tFS mounted at /mnt\n");
            klog_write("[OK] tFS mounted at /mnt\n");
            /* Software Update: a staged update is installed now, then the newest build on the
             * disk takes over (this call returns when this kernel is that build) */
            update_apply_at_boot();
            update_boot_chain();
        } else {
            terminal_writestring("[WARN] tFS mount failed\n");
            klog_write("[WARN] tFS mount failed\n");
        }
    } else {
        terminal_writestring("[INFO] No tFS disk found. Run installer to set up.\n");
        klog_write("[INFO] No tFS disk found.\n");
    }

    bootsplash_progress(82);
    keyboard_init();
    terminal_writestring("[OK] Keyboard initialized\n");
    klog_write("[OK] Keyboard initialized\n");

    /* Must happen before anything ever touches Bochs/VBE (DOOM/vgatest/
     * the 3d rasterizer) -- their text-mode restore afterward needs a
     * known-good copy of the character glyph bitmaps to reload into
     * VGA plane 2, since that VRAM region doesn't survive a VBE
     * session intact. vga_font_load_turkish() below already captures
     * this as a side effect for the TR-Q layout, but the US layout
     * (the more common choice) skipped it entirely until now. */
    vga_font_capture_base();

    /* with a graphical display everything from here is asked on screen (tOS Recovery, the login
     * window); the text questions below are for machines without one */
    int graphical = bootsplash_active();
    if (!graphical) {
    terminal_writestring("\nKeyboard layout: [US] (1) or [TR-Q] (2) ? ");
    for (;;) {
        char c = keyboard_getchar();
        if (c == '1') {
            keyboard_set_layout(KBD_LAYOUT_US);
            terminal_writestring("US\n");
            break;
        } else if (c == '2') {
            keyboard_set_layout(KBD_LAYOUT_TRQ);
            terminal_writestring("TR-Q\n");
            vga_font_load_turkish();
            break;
        }
    }
    }

    if (!tfs_instance.mounted && ata_device_count > 0) {
        if (!graphical && !installer_check_installed()) {
            terminal_writestring("\n");
            installer_run();
            terminal_setcolor(0x07);
            terminal_clear();
        }
        if (!tfs_instance.mounted && installer_check_installed()) {
            if (tfsk_probe_and_mount(&tfs_instance) == 0) {
                tfsk_mount_vfs(&tfs_instance, "/mnt");
                terminal_writestring("[OK] tFS mounted at /mnt\n");
                klog_write("[OK] tFS mounted at /mnt\n");
            }
        }
    }

    /* the folder layout and the accounts (root's file system comes before any login) */
    sysdirs_setup(tfs_instance.mounted);
    auth_init();
    if (!graphical && tfs_instance.mounted && !auth_have_accounts()) {
        installer_setup_accounts();
        auth_init();
    }
    /* an installed system's keyboard layout, chosen when it was installed */
    if (tfs_instance.mounted) {
        uint8_t *kb; uint32_t kn;
        if (uihost_read("/etc/keyboard", &kb, &kn) == 0) {
            if (kn >= 3 && kb[0] == 't' && kb[1] == 'r') { uihost_keyboard_set(1); vga_font_load_turkish(); }
            free(kb);
        }
    }

    int sel = graphical;
    if (!graphical) {
    terminal_writestring("\nGUI? <[No] Yes>  (arrows/y/n, Enter)");
    for (;;) {
        int k = keyboard_yesno();
        if (k == 0) { sel = 0; terminal_writestring("\rGUI? <[No] Yes>  (arrows/y/n, Enter)"); }
        else if (k == 1) { sel = 1; terminal_writestring("\rGUI? < No [Yes]> (arrows/y/n, Enter)"); }
        else { terminal_putchar('\n'); break; }
    }
    }
    if (sel) {
        terminal_writestring("[OK] GUI initialized\n");
    } else {
        terminal_writestring("CLI mode\n");
    }

    terminal_writestring("[OK] System ready\n");
    klog_write("[OK] System ready\n");

    syscall_init();
    terminal_writestring("[OK] Syscalls initialized\n");
    klog_write("[OK] Syscalls initialized\n");

    bootsplash_progress(88);
    net_init();
    bootsplash_progress(93);

    micropython_init();

    scheduler_init();
    task_spawn(service_boot_task, "services");           /* starts what is switched on once the network is up */
#ifdef TOS_FPU_CONTEXT_SELFTEST
    extern void scheduler_fpu_context_selftest(void);
    scheduler_fpu_context_selftest();
#endif
#ifdef TOS_ELF32_SELFTEST
    int flat_test_pid = proc_spawn("/programs/hello.t");
    if (flat_test_pid < 0 || proc_wait((uint32_t)flat_test_pid) != 0) {
        serial_write("[LEGACY-T-SELFTEST] FAIL flat .t compatibility\n");
    } else {
        serial_write("[LEGACY-T-SELFTEST] PASS flat .t compatibility\n");
    }
    const char *elf_test_path = "/programs/elf32_hello.elf";
    const char *elf_test_argv[] = { elf_test_path, "kernel-args", 0 };
    const char *elf_test_envp[] = { "TOS_ELF32_SELFTEST=1", 0 };
    int elf_test_pid = proc_spawn_argv(elf_test_path, elf_test_argv, elf_test_envp);
    if (elf_test_pid < 0) {
        serial_write("[ELF32-SELFTEST] FAIL: loader rejected test image\n");
    } else if (proc_wait((uint32_t)elf_test_pid) == 0) {
        serial_write("[ELF32-SELFTEST] PASS Linux ELF argv/env/execve/clone/futex\n");
    } else {
        serial_write("[ELF32-SELFTEST] FAIL: test process returned nonzero\n");
    }
#endif
#ifdef TOS_NODE_STATIC_SELFTEST
    {
        /* 64-bit Linux programs: static, then dynamic (glibc's ld.so from /lib64) */
        static const char *const runs[][14] = {
            { "/programs/hello64s", "arg1", 0 },
            { "/programs/hello64d", "arg1", 0 },
            { "/node24/bin/node", "-v", 0 },
            { "/node24/bin/node", "-e", "console.log('node64', process.arch, process.version, 6*7)", 0 },
            { "/node24/bin/node", "/programs/js/t2.js", 0 },
            { "/programs/forktest", 0 },
            { "/programs/ttytest", 0 },
            { "/programs/dupt", 0 },
            { "/programs/ptytest", 0 },
            { "/programs/scmtest", 0 },
            { "/programs/locktest", 0 },
            { "/programs/looptest", 0 },
            { "/programs/proctest", 0 },
            { "/programs/timertest", 0 },
            { "/programs/unixtest", 0 },
            { "/programs/jobtest", 0 },
            { "/programs/semtest", 0 },
            { "/programs/attest", 0 },
            { "/programs/bigtest", 0 },
            { "/programs/benchtest", 0 },
            { "/system/pkg/gcc/bin/gcc", "/programs/gcc/hello.c", "-o", "/tmp/hello", 0 },
            { "/tmp/hello", 0 },
            { "/system/pkg/gcc/bin/g++", "/programs/gcc/hello.cc", "-o", "/tmp/hellocc", 0 },
            { "/tmp/hellocc", 0 },
            { "/system/pkg/make/bin/make", "-C", "/programs/gcc/mk", 0 },
            { "/programs/gcc/mk/prog", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/zlib_test.c", "-o", "/tmp/t_zlib", "-lz", 0 },
            { "/tmp/t_zlib", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/openssl_test.c", "-o", "/tmp/t_openssl", "-lcrypto", 0 },
            { "/tmp/t_openssl", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/lzma_test.c", "-o", "/tmp/t_lzma", "-llzma", 0 },
            { "/tmp/t_lzma", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/ncurses_test.c", "-o", "/tmp/t_ncurses", "-lncurses", 0 },
            { "/tmp/t_ncurses", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/readline_test.c", "-o", "/tmp/t_readline", "-lreadline","-lncurses", 0 },
            { "/tmp/t_readline", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/ffi_test.c", "-o", "/tmp/t_ffi", "-lffi", 0 },
            { "/tmp/t_ffi", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/bz2_test.c", "-o", "/tmp/t_bz2", "-lbz2", 0 },
            { "/tmp/t_bz2", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/sqlite_test.c", "-o", "/tmp/t_sqlite", "-lsqlite3", 0 },
            { "/tmp/t_sqlite", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/expat_test.c", "-o", "/tmp/t_expat", "-lexpat", 0 },
            { "/tmp/t_expat", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/pcre2_test.c", "-o", "/tmp/t_pcre2", "-lpcre2-8", 0 },
            { "/tmp/t_pcre2", 0 },
            { "/system/pkg/gcc/bin/gcc", "-O1", "-I/programs/gcc/libtests/", "/programs/gcc/libtests/yaml_test.c", "-o", "/tmp/t_yaml", "-lyaml", 0 },
            { "/tmp/t_yaml", 0 },
            { "/system/pkg/sqlite/bin/sqlite3", ":memory:", "select sqlite_version(), 6*7;", 0 },
            { "/system/pkg/bzip2/bin/bzip2", "-kf", "/programs/gcc/hello.c", 0 },
            { "/system/pkg/bzip2/bin/bzip2", "-t", "/programs/gcc/hello.c.bz2", 0 },
            { "/system/pkg/pcre2/bin/pcre2grep", "-c", "int main", "/programs/gcc/hello.c", 0 },
            { "/system/pkg/ncurses/bin/tput", "-T", "xterm", "cup", "3", "4", 0 },
            { "/system/pkg/expat/bin/xmlwf", "-v", 0 },
            { "/system/pkg/ripgrep/bin/rg", "--version", 0 },
            { "/system/pkg/ripgrep/bin/rg", "-q", "int main", "/programs/gcc/hello.c", 0 },
            { "/system/pkg/ripgrep/bin/rg", "-c", "CHECK", "/programs/gcc/libtests", 0 },
            { "/system/pkg/ripgrep/bin/rg", "--files", "/programs/gcc", 0 },
            { "/system/pkg/vim/bin/vim", "--version", 0 },
            { "/system/pkg/vim/bin/vim", "-es", "-u", "NONE", "-c", "call writefile(['ok'], '/tmp/vimtest.txt')", "-c", "q", 0 },
            { "/system/pkg/nano/bin/nano", "--version", 0 },
            { "/system/pkg/tmux/bin/tmux", "-V", 0 },
            { "/system/pkg/htop/bin/htop", "--version", 0 },
            { "/system/pkg/python3/bin/python3.14", "-u", "/programs/py/pytest1.py", 0 },
            { "/system/pkg/python3/bin/python3.14", "-u", "/programs/py/pytest2.py", 0 },
            { "/system/pkg/python3/bin/python3.14", "-c", "import tkinter; print('tk', tkinter.TkVersion, tkinter.Tcl().eval('expr {6*7}'))", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t1.sh", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t2.sh", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t3.sh", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t4.sh", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t5.sh", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t6.sh", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t7.sh", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t8.sh", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t9.sh", 0 },
            { "/system/pkg/jq/bin/jq", "--version", 0 },
            { "/system/pkg/jq/bin/jq", "-n", "-e", "[1,2,3] | add == 6", 0 },
            { "/system/pkg/jq/bin/jq", "-n", "-e", "{\"a\":{\"b\":[10,20,30]}} | .a.b[1] == 20 and (.a.b | map(.*2) | add) == 120", 0 },
            { "/system/pkg/openssh/bin/ssh", "-V", 0 },
            { "/system/pkg/openssh/bin/ssh-keygen", "-t", "ed25519", "-N", "", "-f", "/tmp/k", 0 },
            { "/system/pkg/openssh/bin/ssh-keyscan", "-T", "20", "github.com", 0 },
            { "/system/pkg/xz/bin/xz", "--version", 0 },
            { "/system/pkg/xz/bin/xz", "-9", "-k", "-f", "-T", "2", "/system/pkg/openssh/bin/ssh", 0 },
            { "/system/pkg/xz/bin/xz", "-t", "/system/pkg/openssh/bin/ssh.xz", 0 },
            { "/system/pkg/xz/bin/xz", "-d", "-k", "-f", "/system/pkg/openssh/bin/ssh.xz", 0 },
            { "/system/pkg/openssh/bin/ssh", "-V", 0 },
            { "/programs/st", "/system/pkg/git/libexec/git-core/git", "/system/pkg/git/libexec/git-core:/programs", 0 },
            { "/system/pkg/git/bin/git", "--version", 0 },
            { "/system/pkg/git/bin/git", "init", "/tmp/g", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/g", "-c", "user.name=t", "-c", "user.email=t@t", "commit", "--allow-empty", "-m", "first", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/g", "log", "--oneline", 0 },
            { "/system/pkg/git/bin/git", "clone", "--depth", "1", "https://github.com/octocat/Hello-World.git", "/tmp/c", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/c", "log", "--oneline", "-1", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/c", "mv", "README", "README2", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/c", "status", "--short", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/c", "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-m", "rename", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/c", "log", "--oneline", 0 },
            { "/system/pkg/git/bin/git", "clone", "--depth", "1", "--filter=blob:none", "--sparse", "https://github.com/Artfical/tOS.git", "/tmp/t", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/t", "sparse-checkout", "set", "boot", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/t", "status", "--short", 0 },
            { "/system/pkg/git/bin/git", "-C", "/tmp/t", "log", "--oneline", "-3", 0 },
            { "/node24/bin/node", "/programs/js/cp.js", 0 },
            { "/programs/ptrtest", 0 },                                                   /* ptrace: breakpoints, steps, system calls, signals */
            { "/programs/wintest", 0 },                                                   /* what Wine asks: fault signals, GS base, tgkill, socket stat, shared mappings, 300 files */
            { "/system/pkg/strace/bin/strace", "-f", "-o", "/tmp/st.txt", "/system/pkg/busybox/bin/busybox", "sh", "-c", "/system/pkg/busybox/bin/busybox echo traced", 0 },
            { "/system/pkg/busybox/bin/busybox", "grep", "-c", "write(1, \"traced", "/tmp/st.txt", 0 },
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t12.sh", 0 },       /* gdb and strace (the gdb, strace and gcc packages) */
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t10.sh", 0 },       /* Go (only when the go package is in the initrd) */
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t11.sh", 0 },       /* Rust (the rust package) */
            { "/system/pkg/busybox/bin/busybox", "sh", "/programs/gt/t13.sh", 0 },       /* Wine (the wine package) */
            { 0 } };
        for (int i = 0; runs[i][0]; i++) {
            const char *const *av = runs[i];
            if (!strcmp(av[0], "!sleep")) {                  /* "!sleep" ms */
                int n = 0;
                for (const char *c = av[1]; c && *c >= '0' && *c <= '9'; c++) n = n * 10 + (*c - '0');
                task_sleep((uint32_t)n);
                continue;
            }
            if (!strcmp(av[0], "!service")) {                /* "!service" start|stop|status|log name */
                static char sb[2048];
                service_info_t li[SERVICE_MAX];
                serial_write("[SVC-TEST] "); serial_write(av[1]); serial_write(" "); serial_write(av[2]); serial_write(": ");
                if (!strcmp(av[1], "start")) { int r = service_start(av[2]); serial_write(r ? service_strerror(r) : "ok"); }
                else if (!strcmp(av[1], "stop")) { int r = service_stop(av[2]); serial_write(r ? service_strerror(r) : "ok"); }
                else if (!strcmp(av[1], "enable")) { int r = service_enable(av[2], 1); serial_write(r ? service_strerror(r) : "ok"); }
                else if (!strcmp(av[1], "disable")) { int r = service_enable(av[2], 0); serial_write(r ? service_strerror(r) : "ok"); }
                else if (!strcmp(av[1], "status")) {
                    int n = service_list(li, SERVICE_MAX);
                    serial_write("not listed");
                    for (int k = 0; k < n; k++) if (!strcmp(li[k].name, av[2])) {
                        serial_write(li[k].running ? "running" : "stopped");
                        serial_write(li[k].enabled ? ", enabled" : ", not enabled");
                    }
                } else if (!strcmp(av[1], "log")) { service_log(av[2], sb, sizeof(sb)); serial_write("\n"); serial_write(sb); }
                serial_write("\n");
                continue;
            }
            if (av[0][0] == '!') {                            /* "!loss" N: drop N frames per thousand from here on */
                int n = 0;
                for (const char *c = av[1]; c && *c >= '0' && *c <= '9'; c++) n = n * 10 + (*c - '0');
                net_test_loss_permille = n;
                continue;
            }
            const char *const progs[] = { av[0] };
            if (!fsbridge_exists(av[0])) continue;
            const char *ev[] = { "HOME=/root", "PATH=/programs", 0 };
            serial_write("[X64-TEST] start ");
            for (int k = 0; av[k]; k++) { serial_write(av[k]); serial_write(" "); }
            serial_write("\n");
            extern int linux64_trace;
            linux64_trace = 0;
            int pid = proc_spawn_argv(progs[0], av, ev);
            int code = pid < 0 ? pid : proc_wait((uint32_t)pid);
            char b[16];
            serial_write("[X64-TEST] exit=");
            if (code < 0) { serial_write("-"); code = -code; }
            sprintf_u32(b, (uint32_t)code);
            serial_write(b);
            serial_write("\n");
        }
    }
    {
        {
            /* glibc piece by piece: printf, getrlimit, atexit, threads, a big malloc, returning from main */
            const char *lt = "/programs/libc-test";
            const char *lt_argv[] = { lt, 0 };
            int lp = proc_spawn_argv(lt, lt_argv, 0);
            int ls = lp < 0 ? lp : proc_wait((uint32_t)lp);
            char lb[12];
            sprintf_u32(lb, (uint32_t)ls);
            serial_write("[LIBC-TEST] exit=");
            serial_write(lb);
            serial_write("\n");
        }
        {
            /* tpkg end to end: Node comes from update.artfical.com, not from the initrd */
            static const char *const steps[] = {
                "tpkg info git", "tpkg install git", "tpkg list", "tpkg remove curl", "tpkg info curl",
                "git --version", "tpkg which git", "tpkg which curl", "curl --version", "tpkg search http", "tpkg remove git", "tpkg remove curl", "tpkg list",
                0 };
            static char out[16384];
            {
                static const char py[] = "import math\nprint('mpy', 6*7, math.sqrt(2.0), [x*x for x in range(5)], {'a': 1})\n"
                                         "s = 0\nfor i in range(100000): s += i\nprint('sum', s, 2**70)\n";
                fsbridge_create("/tmp/t.py");
                fsbridge_write("/tmp/t.py", py, sizeof(py) - 1, 0);
            }
            /* the fork/exec test initrd skips these (they download 90 MB) */
            for (int i = 0; steps[i] && !fsbridge_exists("/programs/forktest") && !fsbridge_exists("/programs/skip-tpkg"); i++) {
                const char *step = steps[i];
                if (step[0] == '!') {                   /* not on an installed system's disk */
                    if (installer_check_installed()) continue;
                    step++;
                }
                serial_write("[TPKG-STEP] $ ");
                serial_write(step);
                serial_write("\n");
                out[0] = 0;
                {
                    /* as after sudo: the password counts as given (an installed disk's root has one) */
                    static char line[512];
                    char *argv_[32];
                    int argc_ = 0;
                    strncpy(line, step, sizeof(line) - 1);
                    for (char *c = line; *c && argc_ < 31;) {
                        while (*c == ' ') *c++ = 0;
                        if (!*c) break;
                        argv_[argc_++] = c;
                        while (*c && *c != ' ') c++;
                    }
                    terminal_capture_start(out, sizeof(out));
                    auth_command_begin();
                    auth_mark_confirmed();
                    shell_dispatch(argc_, argv_);
                    terminal_capture_stop();
                }
                serial_write(out);
                {
                    udp_sock_info_t us[32];
                    char nb[12];
                    sprintf_u32(nb, (uint32_t)udp_get_sockets(us, 32));
                    serial_write("[TPKG-STEP] done (udp sockets in use: ");
                    serial_write(nb);
                    serial_write(")\n");
                }
            }
        }
        {
            /* sockets: DNS through glibc's resolver, a TCP connection, HTTP */
            const char *nt = "/programs/net-test";
            const char *nt_argv[] = { nt, 0 };
            int np = proc_spawn_argv(nt, nt_argv, 0);
            int ns = np < 0 ? np : proc_wait((uint32_t)np);
            char nb[12];
            sprintf_u32(nb, (uint32_t)ns);
            serial_write("[NET-TEST] exit=");
            serial_write(nb);
            serial_write("\n");
        }
        const char *glibc_path = "/programs/glibc-hello";
        const char *glibc_argv[] = { glibc_path, 0 };
        int glibc_pid = proc_spawn_argv(glibc_path, glibc_argv, 0);
        int glibc_status = glibc_pid < 0 ? glibc_pid : proc_wait((uint32_t)glibc_pid);
        if (glibc_status == 0)
            serial_write("[GLIBC-SELFTEST] PASS static ELF return/exit\n");
        else
            serial_write("[GLIBC-SELFTEST] FAIL static ELF return/exit\n");

        const char *node_path = "/programs/node";
        /* first without V8's event loop: the version (no V8 at all), then plain synchronous JS */
        static const char *const quick[5][12] = {
            { "/programs/node", "--version", 0 },
            { "/programs/node", "-e", "console.log('sync-js-ok', 6 * 7)", 0 },
            { "/programs/node", "/npm/bin/npm-cli.js", "--version", 0 },
            { "/programs/node", "/programs/js/t2.js", 0 },
            { "/programs/node", "/npm/bin/npm-cli.js", "install", "is-number@7.0.0", "--prefix", "/tmp/np", "--no-audit", "--no-progress", "--loglevel", "silly", 0 },
        };
        static const char *const quick_name[5] = { "--version", "sync -e", "npm --version", "network t2.js", "npm install" };
        for (int q = 0; q < 5; q++) {
            static const char *const quick_env[] = { "HOME=/root", "PATH=/programs", "TMPDIR=/tmp", 0 };
            { extern int linux32_trace; linux32_trace = 0; }
            int qp = proc_spawn_argv(node_path, (const char **)quick[q], (const char **)quick_env);
            int qs = qp < 0 ? qp : proc_wait((uint32_t)qp);
            serial_write("[NODE-QUICK] ");
            serial_write(quick_name[q]);
            serial_write(" exit=");
            char qb[12];
            sprintf_u32(qb, (uint32_t)qs);
            serial_write(qb);
            serial_write("\n");
        }
        const char *node_argv[] = { node_path, "/programs/js/t1.js", 0 };
        const char *node_envp[] = { "HOME=/root", "PATH=/programs", "UV_THREADPOOL_SIZE=1", 0 };
        int node_pid = proc_spawn_argv(node_path, node_argv, node_envp);
        if (node_pid < 0) {
            serial_write("[NODE-SELFTEST] FAIL: could not load static Node ELF\n");
        } else {
            int node_status = proc_wait((uint32_t)node_pid);
            if (node_status == 0)
                serial_write("[NODE-SELFTEST] PASS static Node --version\n");
            else
                serial_write("[NODE-SELFTEST] FAIL static Node exit=");
            if (node_status != 0) {
                char status_buf[12];
                sprintf_u32(status_buf, (uint32_t)node_status);
                serial_write(status_buf);
                serial_write("\n");
            }
        }
    }
#endif
    bootsplash_progress(97);
    terminal_writestring("[OK] Scheduler initialized\n");
    klog_write("[OK] Scheduler initialized\n");

    /* from here on everything runs as whoever logs in; what the kernel started so far stays root */
    if (!graphical) shell_login();
    else auth_set_session(0, 0);

    shell_init();

    if (sel) {
        gui_init();
        /* the first screen: the login window on an installed system, tOS Recovery otherwise */
        extern int wm_gfx_mode;
        if (graphical && wm_gfx_mode) {
            int installed = tfs_instance.mounted && auth_have_accounts();
            /* tOS Recovery on an installed system: asked for with bootrec, or Shift held while it started */
            int recovery = installed && (update_recovery_pending() | keyboard_shift_seen() | keyboard_shift_held());
            if (recovery) klog_write("boot: tOS Recovery (bootrec or Shift)\n");
            wm_gfx_set_session(installed && !recovery ? 2 : 1);
        } else if (graphical) { bootsplash_end(); shell_login(); }
        wm_run();
    } else {
        shell_run();
    }
}

#ifndef SCSI_H
#define SCSI_H

#include <stdint.h>

/* SCSI disks. A controller's driver only carries one command to one target and says how it ended; the disk commands are here. */

#define SCSI_NONE  0
#define SCSI_READ  1                        /* from the disk */
#define SCSI_WRITE 2

typedef struct {
    const char *name;
    int targets;                            /* 0 .. targets - 1 are asked for */
    int own;                                /* the controller's own number on the bus, -1 = none */
    /* data is one piece of memory below 4 GB; sense gets 18 bytes. Returns the SCSI status (0 = good), -1 = nobody answered */
    int (*command)(int target, const uint8_t *cdb, int cdb_len, void *data, uint32_t len, int direction, uint8_t *sense, uint32_t ms);
} scsi_hba_t;

typedef struct {
    const scsi_hba_t *hba;
    int target;
    uint32_t sector_size;
    uint64_t sectors;
    char model[41];
} scsi_disk_t;

int scsi_init(void);                        /* finds the controllers and registers their disks; returns how many */
int scsi_rw(scsi_disk_t *d, uint64_t lba, uint32_t count, void *buf, int write);
int scsi_flush(scsi_disk_t *d);

const scsi_hba_t *pvscsi_init(void);        /* VMware Paravirtual */
const scsi_hba_t *mptscsi_init(void);       /* LSI Logic 53C1030 (parallel) and SAS1064/1068 */

#endif

//              ---- floppy.h ----
// this source code (making up part of the floppy driver)
// is copyright 2008 John Hawthorn and ScottNZ LTD, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#ifndef _FLOPPY_H
#define _FLOPPY_H

#include "sys/types.h"

#define SECTOR 512
#define DRIVES 2 // (what the CMOS knows about)

// dma.c: a buffer that the DMA controller can use. false: there's no memory for it
#define DMA_SIZE 0x5000 // (more than a track)
extern u8 *dma_buffer;
bool dma_init(void);
// The next transfer from the floppy goes in it
void dma_start(size_t size);

// fdc.c: the controller. false: there isn't one (or it doesn't answer)
bool fdc_init(void);
// How many blocks a drive's disk has. (0: there's no drive, or nothing's in it)
u32 fdc_blocks(u32 drive);
// Is there still the same disk in a drive ? (Its motor's on after this)
bool fdc_same_disk(u32 drive);
bool fdc_read(u32 drive, u32 block, u32 count, void *to);
// Turn off the motors that haven't been used for a while
void fdc_idle(void);

#endif

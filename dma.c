//              ---- dma.c ----
// this source code (making up part of the floppy driver)
// is copyright 2008 John Hawthorn and ScottNZ LTD, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "sys/os.h"
#include "string.h"
#include "extra/io.h"

#include "floppy.h"

// The ISA DMA controller's channel 2, which is the floppy's
#define CHANNEL 2
#define DMA_ADDRESS (CHANNEL * 2)
#define DMA_COUNT (CHANNEL * 2 + 1)
#define DMA_MASK 0x0A
#define DMA_MODE 0x0B
#define DMA_FLIP_FLOP 0x0C
#define DMA_PAGE 0x81
#define MASKED 4
#define SINGLE_TO_MEMORY 0x44

// It can only get to the first 16 MB, and not past a multiple of 64 KB
#define FIRST 0x100000
#define LAST 0x1000000
#define BOUNDARY 0x10000

u8 *dma_buffer;
static pointer physical;

bool dma_init(void){
	for(physical = FIRST; physical < LAST; physical += BOUNDARY){
		dma_buffer = palloc(physical, DMA_SIZE);
		if(dma_buffer == NULL){
			continue; // (something else has it)
		}
		// (there could be nothing there)
		volatile u8 *p = dma_buffer;
		bool works = true;
		for(size_t i = 0; i < DMA_SIZE; i += SECTOR){
			p[i] = 0x5A;
			works = works && p[i] == 0x5A;
			p[i] = 0xA5;
			works = works && p[i] == 0xA5;
		}
		if(works){
			return true;
		}
		bunalloc((pointer)dma_buffer, DMA_SIZE);
	}
	return false;
}

void dma_start(size_t size){
	outportb(DMA_MASK, MASKED | CHANNEL);
	outportb(DMA_FLIP_FLOP, 0);
	outportb(DMA_MODE, SINGLE_TO_MEMORY | CHANNEL);
	outportb(DMA_ADDRESS, physical & 0xFF);
	outportb(DMA_ADDRESS, (physical >> 8) & 0xFF);
	outportb(DMA_PAGE, (physical >> 16) & 0xFF);
	outportb(DMA_COUNT, (size - 1) & 0xFF);
	outportb(DMA_COUNT, ((size - 1) >> 8) & 0xFF);
	outportb(DMA_MASK, CHANNEL);
}

#include "io.h"
#include "os.h"
#include "locks.h"
#include "dma.h"
#include "diag.h"

static const u8 __attribute__((unused)) transferrate[5] = {2, 0, 1, 0, 3};
static const u8 tracksize[5] = {9, 15, 9, 18, 18};   //not sure about the last ones...
static const u8 gapsize[5] = {42, 42, 27, 27, 27};

#define numheads 2		//assume double density

typedef struct{
	u8 type;
	u8 currcyl;
	bool needcalibrate;
	bool motoron;
} floppy_t;

static u8 currfloppy;

static u8 DOR;
static u8 ST0;
static u8 __attribute__((unused)) ST1;
static u8 __attribute__((unused)) ST2;

// some systems support four
static floppy_t floppys[2];

static bool floppy_outb(u8 output) {
	for (int x = 0; x < 50; x++) {
		if ((inportb(0x3F4) & (128 | 64)) >= 128) {
			outportb(0x3F5, output);
			return true;
		}
		i_give_up();
	}
	//printf("\n***FLOPPY ERROR***\ncannot send:%x\n", output);
	return false;
}

static u8 floppy_inb(void) {
	while(!(inportb(0x3F4) & 0x80)) i_give_up();
	return inportb(0x3F5);
}

static void getinterupt_status(void){
	floppy_outb(0x08);
	ST0 = floppy_inb();
	floppys[currfloppy].currcyl = floppy_inb();
}

static void fdreset(void){
	DOR = 0x0c;
	outportb(0x3f2, 0x00);
	outportb(0x3f2, DOR);
	wait_for_irq(6);
	
	floppy_outb(0x03);i_give_up();
	floppy_outb(0xdf);i_give_up();
	floppy_outb(0x02);i_give_up();
}

static void startmotor(u8 drive){
	//while((inportb(0x3f4) & 0xc0) == 0x80) i_give_up();
	currfloppy = drive;
	//start motor and select drive
	floppys[drive].motoron = true;
	DOR = (DOR | (0x10 << drive) | drive);
	outportb(0x3f2, DOR);
	
	i_give_up();	//probably need more delay
	
}

static void stopmotor(u8 drive){
	DOR = (DOR & ~(drive | (0x10 << (drive))));
	floppys[drive].motoron = false;
	outportb(0x3f2, DOR);
	currfloppy = 0xFF;
	i_give_up();
}

static void recalibrate(void){
	floppys[currfloppy].currcyl = 0xFF;
	while (floppys[currfloppy].currcyl != 0) {
		floppy_outb(7);
		floppy_outb(currfloppy);
		//wait_for_irq(6);
		getinterupt_status();
	}
}

static bool seek(bool head, u8 cyl){
	floppy_outb(0xf);
	floppy_outb(currfloppy | (head << 3));
	floppy_outb(cyl);
	wait_for_irq(6);
	
	getinterupt_status();
	
	return (floppys[currfloppy].currcyl == 0);
}

static void read(bool head, u8 cyl, u8 sect){
	floppy_outb(0x66);
	floppy_outb(currfloppy | (head << 2));
	floppy_outb(cyl);
	floppy_outb(head);
	floppy_outb(sect);
	
	floppy_outb(2);  //512
	floppy_outb(tracksize[floppys[currfloppy].type]);
	floppy_outb(gapsize[floppys[currfloppy].type]);
	floppy_outb(0xff);
}

void entry(void){
	set_ipc_name("DISK-FLOPPY");

	grab_ioports(0x3F0, 8);
	//grab_ioports(0x370, 8); //secondary address, currently unused
	
	i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();
	i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();
	
	printf("reseting..\n");
	
	fdreset();
	
	grab_ioports(0x70, 2);
	
	outportb(0x70, 0x10);
	u8 temp = inportb(0x71);
	
	release_ioports(0x70, 2);
	
	floppys[0].type = (temp >> 4) & 0xF;
	floppys[1].type = temp & 0xF;
	
	///////////////////////////////////////////////////////////////////
	u32 code;
	thread_num sender;
	u32 lba;
	
	u8 sector, cylinder, head;
	while(1){
		receive_ipc(&sender, &code, &lba, 4, NULL, 0);
		
		if(code < 4){		//read command
			startmotor(code);
			
			sector = (lba % tracksize[floppys[currfloppy].type])+1;
			cylinder = (lba / tracksize[floppys[currfloppy].type]) / numheads;
			head = (lba / tracksize[floppys[currfloppy].type]) % numheads;
			
			recalibrate();
			seek(head, cylinder);
			
			dma_area floppydma = create_dma_area(512);
			start_dma(floppydma, 2, 0x56, 512);
			
			read(head, cylinder, sector);
			
			while(!is_dma_finished(floppydma));		//wait for transfer to end
			
			send_ipc(sender, 1, floppydma.buffer, 512, NULL, 0);
			
			destroy_dma_area(floppydma);
			
			stopmotor(code);
			
		}else if(code >= 4 && code < 8){		//write command
			printf("Floppy: Timmy is too lazy to teach me how to write");
		}else{
			printf("Floppy: Unknown IPC code (0x%x) from %i\n", (int)code, (int)sender.pid);
		}
		
		i_give_up();
	}
	
	while(1) i_give_up();
}

#include "io.h"
#include "os.h"
#include "locks.h"
#include "dma.h"
#include "diag.h"
#include "vfs.h"
#include "malloc.h"
#include "string.h"
#include "threads.h"

static const u8 __attribute__((unused)) transferrate[6] = {0, 2, 0, 1, 0, 3};
static const u8 tracksize[6] = {0, 9, 15, 9, 18, 18};   //not sure about the last ones...
static const u8 gapsize[6] = {0, 42, 42, 27, 27, 27};

#define numheads 2		//assume double density

static thread_num vfs;
static thread_num mainfloppy;

typedef struct{
	u8 type;
	u8 currcyl;
	bool needcalibrate;
	bool motoron;
	u8 motoroffdelay;
} floppy_t;

static u8 currfloppy;

static u8 DOR;
static u8 ST0;
static u8 __attribute__((unused)) ST1;
static u8 __attribute__((unused)) ST2;

// some systems support four
// The controller has 4 drives (the CMOS only reports the first 2)
static floppy_t floppys[4];

static bool floppy_outb(u8 output) {
	for(int x = 0; x < 50; x++) {
		if((inportb(0x3F4) & (128 | 64)) >= 128) {
			outportb(0x3F5, output);
			return true;
		}
		i_give_up();i_give_up();
	}
	dprintf("\n***FLOPPY ERROR***\ncannot send:%x\n", output);
	return false;
}

/*u8 floppy_inb() {
	while(!(inportb(0x3F4) & 0x80)) i_give_up();
	return inportb(0x3F5);
}*/

static u8 floppy_inb(void){
	for(int x = 0; x < 50; x++){
		if(inportb(0x3f4) & 0xc0){
			i_give_up();i_give_up();
			return inportb(0x3f5);
		}
	}
	dprintf("\n***FLOPPY ERROR***\ncannot recieve\n");
	return 0xff;
} 

static void getinterupt_status(void){
	floppy_outb(0x08);
	ST0 = floppy_inb();
	//printf("ST0 = 0x%x\n", ST0);
	floppys[currfloppy].currcyl = floppy_inb();
}

static void fd_configure(void){
	floppy_outb(0x13);//i have no idea about these
	floppy_outb(0x00);   
	floppy_outb(0x51);
	floppy_outb(0x00);
}
		
static void fdreset(void){
	DOR = 0x0c;
	outportb(0x3f2, 0x08);
	outportb(0x3f2, DOR);
	wait_for_irq(6);
	
	getinterupt_status();getinterupt_status();getinterupt_status();getinterupt_status();
	
	fd_configure();
	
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
	
	i_give_up();//i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();
	
}

static void stopmotor(u8 drive){
	DOR = (DOR & ~(drive | (0x10 << (drive))));
	floppys[drive].motoron = false;
	outportb(0x3f2, DOR);
	currfloppy = 0xFF;
	i_give_up();
}

static bool recalibrate(void){
	floppys[currfloppy].currcyl = 0xFF;
	while (floppys[currfloppy].currcyl != 0) {
		floppy_outb(7);
		floppy_outb(currfloppy);
		
		getinterupt_status();
		
		while(!(ST0 & 0x20)){
			if(ST0 & 0x10){
				dprintf("Recalibrate failed, STO=0x%x\n", ST0);
				return false;
			}
			i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();
			getinterupt_status();
		}
	}
	return true;
}

static bool seek(bool head, u8 cyl){
	while(floppys[currfloppy].currcyl != cyl){
		
		floppy_outb(0xf);
		floppy_outb(currfloppy | (head << 3));
		floppy_outb(cyl);
		wait_for_irq(6);
		
		getinterupt_status();
				
		while(!(ST0 & 0x20)){
			if(ST0 & 0x10){
				dprintf("Seek failed, STO=0x%x\n", ST0);
				return false;
			}
			i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();
			getinterupt_status();
		}
	}
	
	return true;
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

	//dprintf("read: waiting for irq...\n");
	
	wait_for_irq(6);

	//dprintf("read: irq recieved...\n");
}

static void write(bool head, u8 cyl, u8 sect){
	floppy_outb(0x65);
	floppy_outb(currfloppy | (head << 2));
	floppy_outb(cyl);
	floppy_outb(head);
	floppy_outb(sect);
	
	floppy_outb(2);  //512
	floppy_outb(tracksize[floppys[currfloppy].type]);
	floppy_outb(gapsize[floppys[currfloppy].type]);
	floppy_outb(0xff);
	
	wait_for_irq(6);
}

static void floppy_change(u8 drive){
	detectfs_request floppyrequest;
	floppyrequest.device_handler = mainfloppy;
	floppyrequest.readcode	= drive;
	floppyrequest.writecode	= drive + 4;
			
	send_ipc(vfs, 0xff, &floppyrequest, sizeof(detectfs_request), NULL, 0);
}


static void floppy_check_thread(void){
	if(floppys[0].type != 0){
		floppy_change(0);
	}
	if(floppys[1].type != 0){
		floppy_change(1);
	}
	while(1){
		thread_sleep(100);  //make this larger later
		dprintf("floppy: 1 secs up\n");
		
		for(int i = 0; i < 2; i++){
			if(floppys[i].motoroffdelay){
				floppys[i].motoroffdelay--;
			}else if(floppys[i].motoron){
				printf("stopping motor");
				stopmotor(i);
			}
		}
		
		if(inportb(0x3f7) & 0x80){
			//i don't know how to figure out what floppy changed
			dprintf("floppy change!\n");
			floppy_change(0);
		}
	}
}


void entry(void){
	set_ipc_name("DISK-FLOPPY");
	
	vfs = get_vfs();
	mainfloppy = who_am_i();
	
	grab_ioports(0x70, 2);
	
	outportb(0x70, 0x10);
	u8 temp = inportb(0x71);
	
	release_ioports(0x70, 2);
	
	if(temp == 0){	
		dprintf("Floppy: No floppys found\n");
		return;
	}
	
	floppys[0].type = (temp >> 4) & 0xF;
	floppys[1].type = temp & 0xF;
	
	grab_ioports(0x3F0, 8);
	//grab_ioports(0x370, 8); //secondary address, currently unused
	
	fdreset();
	
	i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();i_give_up();
	
	create_thread(&floppy_check_thread, 1024, NULL);
	

	
	u32 code;
	thread_num sender;
	u32 lba;
	
	u8 sector, cylinder, head;
	while(1){
		receive_ipc(&sender, &code, &lba, 4, NULL, 0);
		
		if(code < 4){		//read command
			floppys[code].motoroffdelay = 0xff;
			
			startmotor(code);

			
			
			sector = (lba % tracksize[floppys[currfloppy].type])+1;
			cylinder = (lba / tracksize[floppys[currfloppy].type]) / numheads;
			head = (lba / tracksize[floppys[currfloppy].type]) % numheads;
			
//			dprintf("Floppy: seeking...\n");	
			
			recalibrate();
			seek(head, cylinder);

			dma_area floppydma = create_dma_area(512);
			
//			dprintf("Floppy: reading...\n");

			start_dma(floppydma, 2, 0x46, 512);	// single transfers, device to memory

			read(head, cylinder, sector);
				
//			dprintf("Floppy: read...\n");	

			wait_for_dma(floppydma);		//wait for transfer to end
			
			char *floppy_buffer = (char *) malloc(512);
			
			memcpy(floppy_buffer, floppydma.buffer, 512);

//			dprintf("Floppy: sending buffer...\n");
	
			send_ipc(sender, 1, floppy_buffer, 512, NULL, 0);
			free(floppy_buffer);
			
			destroy_dma_area(floppydma);
			
			floppys[code].motoroffdelay = 3;   //give 3 seconds delay
			//stopmotor(code);
			
		}else if(code >= 4 && code < 8){		//write command
			startmotor(code-4);
			
			sector = (lba % tracksize[floppys[currfloppy].type])+1;
			cylinder = (lba / tracksize[floppys[currfloppy].type]) / numheads;
			head = (lba / tracksize[floppys[currfloppy].type]) % numheads;
			
			dma_area floppydma = create_dma_area(512);
			
			receive_ipc_from(sender, NULL, floppydma.buffer, 512, NULL, 0);
			
			recalibrate();
			seek(head, cylinder);
			
			start_dma(floppydma, 2, 0x54, 512);
			
			write(head, cylinder, sector);
			
			wait_for_dma(floppydma);		//wait for transfer to end
			
			send_ipc(sender, 1, NULL, 0, NULL, 0);
			
			destroy_dma_area(floppydma);
			
			stopmotor(code);
		}else{
			char dumb_name[16];
			get_thread_name(sender, dumb_name, sizeof(dumb_name));
			dprintf("Floppy: Unknown IPC code (0x%x) from %s\n", (int)code, dumb_name);
		}
	}
}

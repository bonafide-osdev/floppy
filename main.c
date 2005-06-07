/*******************************************************************
 ** A floppy driver (read only) designed for bfos                 **
 **                                                               **
 ** Contains 2 hacks, due to buggy DMA code (nick's fault), and   **
 ** other other DMA issues (my fault).                            **
 ** Works fine, but slowly                                        **
 **                                                               **
 ** By John Hawthorn                                              **
 *******************************************************************/

#include "io.h"
#include "os.h"
#include "locks.h"
#include "dma.h"
#include "diag.h"
#include "vfs/vfs.h"
#include "malloc.h"
#include "string.h"
#include "threads.h"
#include "block.h"

static const u8 __attribute__((unused)) transferrate[6] = {0, 2, 0, 1, 0, 3};
static const u8 tracksize[6] = {0, 9, 15, 9, 18, 18};   //not sure about the last ones...
static const u8 gapsize[6] = {0, 42, 42, 27, 27, 27};

#define numheads 2		//assume double density

static thread_num vfs;
static thread_num mainfloppy;

typedef struct{
	u8 type;
	u16 did;
	u8 currcyl;
	bool needcalibrate;
	bool motoron;
	bool inuse;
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
		if((inportb(0x3F4) & 0xc0) == 0x80) {
			thread_sleep(10);
			outportb(0x3F5, output);
			return true;
		}
		//thread_sleep(10);
		yield();///yield();
	}
	dprintf("\n***FLOPPY ERROR***\ncannot send:%x\n", output);
	return false;
}

static u8 floppy_inb(void){
	for(int x = 0; x < 50; x++){
		if((inportb(0x3f4) & 0xd0) == 0xd0){
			thread_sleep(10);
			return inportb(0x3f5);
		}
		//thread_sleep(10);
		yield();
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
	for(int i = 0; i < 2; i++){
		floppys[i].motoron = false;
		floppys[i].needcalibrate = true;
		floppys[i].currcyl = 0xff;
	}
	
	DOR = 0x0c;
	outportb(0x3f2, 0x08);
	outportb(0x3f2, DOR);
	wait_for_irq(6);
	
	for(int i = 0; i < 4; i++){
		floppy_outb(0x08);
		floppy_inb();
		floppy_inb();
	}
	
	fd_configure();
	
	floppy_outb(0x03);//yield();
	floppy_outb(0xdf);//yield();
	floppy_outb(0x02);yield();
}

static void startmotor(u8 drive){
	//while((inportb(0x3f4) & 0xc0) == 0x80) yield();
	currfloppy = drive;
	//start motor and select drive
	floppys[drive].motoron = true;
	DOR = (DOR | (0x10 << drive) | drive);
	outportb(0x3f2, DOR);
}

static void stopmotor(u8 drive){
	DOR = (DOR & ~(0x3 | (0x10 << (drive))));
	floppys[drive].motoron = false;
	outportb(0x3f2, DOR);
	currfloppy = 0xFF;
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
			yield();//yield();yield();yield();yield();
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
			yield();//yield();yield();yield();yield();
			getinterupt_status();
		}
	}
	
	return true;
}

static void doreadwrite(bool write, bool head, u8 cyl, u8 sect){
	if(write){
		floppy_outb(0x45);	// (MFM write: 0x65 set the skip bit, which writes don't have)
	}else{
		floppy_outb(0x66);
	}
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
	
	ST0 = floppy_inb();
	ST1 = floppy_inb();
	ST2 = floppy_inb();
	floppys[currfloppy].currcyl = floppy_inb();
	floppy_inb();
	floppy_inb();
	floppy_inb();
}

static void floppy_change(u8 drive){
	if(floppys[drive].did != 0xffff){
		u32 olddid = floppys[drive].did;	// (the VFS reads 4 bytes)
		send_ipc(vfs, VFS_dev_remove_dev, &olddid, 4, NULL, 0);
	}
	
	floppys[drive].needcalibrate = true;
	floppys[drive].currcyl = 0xff;
	
	drivereg_request floppyrequest;
	floppyrequest.device_handler = mainfloppy;
	floppyrequest.did = (drive << 4);
	floppyrequest.ownfs = 0;
	
	send_ipc(vfs, VFS_dev_add_dev, &floppyrequest, sizeof(drivereg_request), NULL, 0);
	
	floppys[drive].did = floppyrequest.did;
	send_ipc(vfs, VFS_dev_detect_fs, &floppyrequest.did, 4, NULL, 0);
}


// (not started since svn r453: the motor stays on, and changes aren't looked for)
__attribute__((unused)) static void floppy_check_thread(void){
	if(floppys[0].type != 0){
		floppy_change(0);
	}
	if(floppys[1].type != 0){
		floppy_change(1);
	}
	
	while(1){
		thread_sleep(100);  //make this larger later
		//dprintf("floppy: 1 secs up\n");
		
		for(int i = 0; i < 2; i++){
			if((!(floppys[i].inuse)) && floppys[i].type){
				if(floppys[i].motoroffdelay){
					floppys[i].motoroffdelay--;
				}else if(floppys[i].motoron){
					dprintf("stopping motor\n");
					stopmotor(i);
				}else{
					//the floppy shouldn't be in use
					startmotor(i);
					if(inportb(0x3f7) & 0x80){
						dprintf("floppy change, drive %i\n", i);
						//floppy_change(0);
					}
					stopmotor(i);
				}
			}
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
	floppys[0].did = 0xffff;
	floppys[1].type = temp & 0xF;
	floppys[1].did = 0xffff;
	
	grab_ioports(0x3F0, 8);
	//grab_ioports(0x370, 8); //secondary address, currently unused
	
	fdreset();
	
	yield();yield();yield();//yield();yield();yield();yield();yield();
	
	//create_thread(&floppy_check_thread, 1024, NULL);
	

	
	u32 code;
	thread_num sender;
	struct block_request request;
	
	if(floppys[0].type != 0){
		floppy_change(0);
	}
	
	// A write's sector follows its request, copied (svn r723)
	static unsigned char buffer[512];

	u8 sector, cylinder, head;
	while(1){
		receive_ipc(&sender, &code, &request, sizeof(struct block_request), NULL, 0);
		
		if(code == CODE_disk_read || code == CODE_disk_write){
			bool write = code == CODE_disk_write;
			if(write){
				// (taken first, so it isn't left to be read as a request)
				receive_ipc_from(sender, NULL, buffer, sizeof(buffer), NULL, 0);
			}
			u32 drive = request.did >> 4;
			// (one sector at a time: writes check, as reads have always taken one)
			if(drive >= sizeof(floppys) / sizeof(floppys[0]) || floppys[drive].type == 0 ||
				(write && request.nbsector != 1)){
				send_ipc(sender, 0, NULL, 0, NULL, 0);	// no such drive
				continue;
			}
			dprintf("Floppy using drive %u\n", (unsigned)drive);
			floppys[drive].inuse = true;
			
			if(!(floppys[drive].motoron)){
				startmotor(drive);
				yield();//yield();yield();yield();
			}
			
			
			sector = (request.sector % tracksize[floppys[currfloppy].type])+1;
			cylinder = (request.sector / tracksize[floppys[currfloppy].type]) / numheads;
			head = (request.sector / tracksize[floppys[currfloppy].type]) % numheads;
			
			if(floppys[drive].needcalibrate){
				recalibrate();
			}
			
			if(floppys[drive].currcyl != cylinder){
				seek(head, cylinder);
			}
			
			outportb(0x3f7, 0);
			
			dma_area floppydma = create_dma_area(512);
			
			if(write){
				// (svn's pointed the area at the buffer, which the DMA
				// doesn't read, with the transfer the wrong way)
				memcpy(floppydma.buffer, buffer, 512);
				start_dma(floppydma, 2, 0x4A, 512);	// single transfers, memory to device
			}else{
				start_dma(floppydma, 2, 0x46, 512);	// single transfers, device to memory
			}
			
			doreadwrite(write, head, cylinder, sector);
			
			wait_for_dma(floppydma);		//wait for transfer to end
			
			if(write){
				send_ipc(sender, 1, NULL, 0, NULL, 0);
			}else{
				// (svn r722 sent it as shared memory, where disk_read doesn't look)
				send_ipc(sender, 1, floppydma.buffer, 512, NULL, 0);
			}
			
			destroy_dma_area(floppydma);
			
			floppys[drive].motoroffdelay = 3;   //give 3 seconds delay
			floppys[drive].inuse = false;
			
			dprintf("Finished request\n");
		}else{
			char dumb_name[16];
			get_thread_name(sender, dumb_name, sizeof(dumb_name));
			dprintf("Floppy: Unknown IPC code (0x%x) from %s\n", (unsigned)code, dumb_name);
			send_ipc(sender, 0, NULL, 0, NULL, 0);
		}
	}
}

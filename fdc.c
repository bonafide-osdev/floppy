//              ---- fdc.c ----
// this source code (making up part of the floppy driver)
// is copyright 2008 John Hawthorn and ScottNZ LTD, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "stdio.h"
#include "string.h"
#include "sys/os.h"
#include "extra/io.h"
#include "extra/threads.h"

#include "floppy.h"

#define CMOS_INDEX 0x70
#define CMOS_DATA 0x71
#define CMOS_FLOPPY 0x10

#define FDC_DOR 0x3F2
#define DOR_ON 0x0C // (not being reset, and with DMA and interrupts)
#define DOR_MOTOR(drive) (0x10 << (drive))
#define FDC_MSR 0x3F4
#define MSR_READY 0x80
#define MSR_TO_US 0x40
#define MSR_BUSY 0x10
#define FDC_FIFO 0x3F5
#define FDC_DIR 0x3F7 // (to read)
#define DIR_CHANGED 0x80
#define FDC_CCR 0x3F7 // (to write)
#define FDC_IRQ 6

#define CMD_SPECIFY 0x03
#define CMD_RECALIBRATE 0x07
#define CMD_SENSE_INTERRUPT 0x08
#define CMD_SEEK 0x0F
#define CMD_CONFIGURE 0x13
#define CMD_READ 0x46 // (MFM)

#define ST0_FAILED 0xC0
#define ST0_SEEK_END 0x20
#define ST0_NOTHING 0x80 // (from sense interrupt: there wasn't one)

#define HEADS 2
#define TRIES 3
// (in 100ths of a second)
#define BYTE_TIME 100 // (it's much quicker, but other programs can be running)
#define SEEK_TIME 300
#define READ_TIME 200
#define IDLE_TIME 300
#define SPIN_UP 500 // (but this is in ms)

// (rate: what goes in FDC_CCR)
struct format {
	u8 cylinders, sectors, gap, rate;
};
static const struct format f360 = { 40, 9, 0x2A, 2 }, f720 = { 80, 9, 0x1B, 2 }, f1200 = { 80, 15, 0x1B, 0 },
	f1440 = { 80, 18, 0x1B, 0 }, f2880 = { 80, 36, 0x1B, 3 };

// The formats that a drive can read, by the CMOS's type. (A 1.2 MB drive needs its heads
// moved twice as far for 360 KB disks, which isn't done)
#define FORMATS 3
static const struct format *const types[][FORMATS] = {
	{ NULL },
	{ &f360 },
	{ &f1200 },
	{ &f720 },
	{ &f1440, &f720 },
	{ &f2880, &f1440, &f720 },
	{ &f2880, &f1440, &f720 },
};

static struct drive {
	const struct format *const *formats; // (NULL: there isn't one)
	const struct format *disk; // which its disk has
	bool motor;
	u64 used; // when it last was
	int cylinder; // where its heads are (-1: not known)
} drives[DRIVES];

// What's in dma_buffer: all of one track (drive -1: nothing useful)
static struct {
	int drive;
	u32 track;
} cached = { -1, 0 };

static u8 dor = DOR_ON;

// Messages and idle motors have a thread each
static int lock = 0;

static void lock_grab(void){
	while(__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)){
		thread_sleep(10);
	}
}

static void lock_release(void){
	__atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
}

static u64 now(void){
	u64 time;
	get_time(&time);
	return time;
}

// Wait a moment: only a short one at first, as it's often ready by then. false: it's
// been too long (and it's been looked at since then, as the sleep could be a long one)
struct wait {
	u64 end;
	u32 count;
	bool last;
};

static struct wait wait_for(u32 time){
	return (struct wait){ now() + time, 0, false };
}

static bool wait_more(struct wait *w){
	if(w->count++ < 100){
		yield();
		return true;
	}
	if(w->last){
		return false;
	}
	thread_sleep(10);
	w->last = (now() >= w->end);
	return true;
}

// Interrupts have a thread, so that nothing waits for ever for one
static u32 irqs = 0;

static void count_irqs(void *unused){
	(void)unused;
	while(wait_irq(FDC_IRQ)){
		__atomic_add_fetch(&irqs, 1, __ATOMIC_RELEASE);
	}
	printf("Floppy: can't wait for interrupts\n");
}

static u32 irq_count(void){
	return __atomic_load_n(&irqs, __ATOMIC_ACQUIRE);
}

static bool wait_for_irq(u32 before, struct wait *w){
	while(irq_count() == before){
		if(!wait_more(w)){
			return false;
		}
	}
	return true;
}

static bool wait_status(u8 mask, u8 value, u32 time){
	struct wait w = wait_for(time);
	while((inportb(FDC_MSR) & mask) != value){
		if(!wait_more(&w)){
			return false;
		}
	}
	return true;
}

static bool send(const u8 *bytes, size_t count){
	for(size_t i = 0; i < count; i++){
		if(!wait_status(MSR_READY | MSR_TO_US, MSR_READY, BYTE_TIME)){
			return false;
		}
		outportb(FDC_FIFO, bytes[i]);
	}
	return true;
}

// Get a command's results, which can take a while to start. false if there aren't this many
static bool results(u8 *bytes, size_t count, u32 time){
	for(size_t i = 0; i < count; i++){
		if(!wait_status(MSR_READY | MSR_TO_US | MSR_BUSY, MSR_READY | MSR_TO_US | MSR_BUSY, (i == 0) ? time : BYTE_TIME)){
			return false;
		}
		bytes[i] = inportb(FDC_FIFO);
	}
	return true;
}

// What was an interrupt for ? (ST0_NOTHING: there wasn't one)
static bool sense_interrupt(u8 *st0, u8 *cylinder){
	const u8 command[] = { CMD_SENSE_INTERRUPT };
	if(!send(command, sizeof(command)) || !results(st0, 1, BYTE_TIME)){
		return false;
	}
	return *st0 == ST0_NOTHING || results(cylinder, 1, BYTE_TIME);
}

static bool reset(void){
	cached.drive = -1;
	for(size_t i = 0; i < DRIVES; i++){
		drives[i].cylinder = -1;
	}
	u32 before = irq_count();
	outportb(FDC_DOR, dor & ~0x04);
	thread_sleep(10);
	outportb(FDC_DOR, dor);
	struct wait w = wait_for(BYTE_TIME);
	if(!wait_for_irq(before, &w)){
		return false;
	}
	for(int i = 0; i < 4; i++){ // (it always has four drives)
		u8 st0, cylinder;
		if(!sense_interrupt(&st0, &cylinder)) return false;
	}
	const u8 configure[] = { CMD_CONFIGURE, 0, 0x17, 0 }; // (use its FIFO, and don't poll the drives)
	const u8 specify[] = { CMD_SPECIFY, 0xDF, 0x02 }; // (how fast the heads move and load, and to use DMA)
	return send(configure, sizeof(configure)) && send(specify, sizeof(specify));
}

// Send a command that moves a drive's heads, and wait until it has
static bool move(u32 drive, const u8 *command, size_t size, u8 cylinder){
	struct drive *d = &drives[drive];
	d->cylinder = -1;
	u32 before = irq_count();
	if(!send(command, size)){
		return false;
	}
	struct wait w = wait_for(SEEK_TIME);
	while(wait_for_irq(before, &w)){
		before = irq_count();
		u8 st0, at;
		if(!sense_interrupt(&st0, &at)){
			return false;
		}
		if(st0 != ST0_NOTHING && (st0 & 3) == drive){
			if((st0 & ST0_FAILED) || !(st0 & ST0_SEEK_END) || at != cylinder){
				return false;
			}
			d->cylinder = cylinder;
			return true;
		}
		// (that was an earlier command's)
	}
	return false;
}

static bool recalibrate(u32 drive){
	const u8 command[] = { CMD_RECALIBRATE, drive };
	// (it can stop before it's there, if it started at the last cylinder)
	return move(drive, command, sizeof(command), 0) || move(drive, command, sizeof(command), 0);
}

static bool seek(u32 drive, u8 cylinder){
	if(drives[drive].cylinder == cylinder){
		return true;
	}
	if(drives[drive].cylinder < 0 && !recalibrate(drive)){
		return false;
	}
	const u8 command[] = { CMD_SEEK, drive, cylinder };
	return drives[drive].cylinder == cylinder || move(drive, command, sizeof(command), cylinder);
}

static void motor_on(u32 drive){
	struct drive *d = &drives[drive];
	bool was_on = d->motor;
	d->motor = true;
	dor = (dor & ~3) | DOR_MOTOR(drive) | drive;
	outportb(FDC_DOR, dor);
	if(!was_on){
		thread_sleep(SPIN_UP);
	}
	d->used = now();
}

static bool changed(void){
	return inportb(FDC_DIR) & DIR_CHANGED;
}

// Is there a disk ? (The drive only looks when its heads move)
static bool look_for_disk(u32 drive){
	if(cached.drive == (int)drive){
		cached.drive = -1;
	}
	if(!changed()){
		return true;
	}
	return recalibrate(drive) && seek(drive, 1) && seek(drive, 0) && !changed();
}

// Read some of a track into dma_buffer
static bool read_track(u32 drive, u32 track, u32 first, u32 count){
	const struct format *disk = drives[drive].disk;
	u8 cylinder = track / HEADS, head = track % HEADS;
	cached.drive = -1;
	outportb(FDC_CCR, disk->rate);
	for(int i = 0; i < TRIES; i++){
		if(seek(drive, cylinder)){
			const u8 command[] = { CMD_READ, (head << 2) | drive, cylinder, head, first + 1,
				2, first + count, disk->gap, 0xFF }; // (2: it's 512 bytes)
			u8 result[7];
			dma_start(count * SECTOR);
			if(send(command, sizeof(command)) && results(result, sizeof(result), READ_TIME)){
				if(!(result[0] & ST0_FAILED)){
					return true;
				}
				drives[drive].cylinder = -1; // (the heads could be in the wrong place)
				continue;
			}
		}
		if(!reset()){
			return false;
		}
		outportb(FDC_CCR, disk->rate);
	}
	return false;
}

static bool read_block(u32 drive, u32 block, void *to){
	u32 sectors = drives[drive].disk->sectors, track = block / sectors, sector = block % sectors;
	if(cached.drive != (int)drive || cached.track != track){
		if(read_track(drive, track, 0, sectors)){
			cached.drive = drive;
			cached.track = track;
		}else if(read_track(drive, track, sector, 1)){ // (some of it's bad)
			sector = 0;
		}else{
			return false;
		}
	}
	__asm__ volatile("" : : : "memory"); // (the compiler doesn't know that it's changed)
	memcpy(to, dma_buffer + sector * SECTOR, SECTOR);
	return true;
}

bool fdc_read(u32 drive, u32 block, u32 count, void *to){
	lock_grab();
	bool ok = true;
	for(u32 i = 0; i < count && ok; i++){
		ok = read_block(drive, block + i, (u8 *)to + i * SECTOR);
	}
	drives[drive].used = now();
	lock_release();
	return ok;
}

bool fdc_same_disk(u32 drive){
	lock_grab();
	motor_on(drive);
	bool same = !changed();
	lock_release();
	return same;
}

// Find which format a disk has: it's the first one whose last sector is there
static u32 find_format(u32 drive){
	struct drive *d = &drives[drive];
	for(size_t i = 0; i < FORMATS && d->formats[i] != NULL; i++){
		d->disk = d->formats[i];
		if(read_track(drive, 0, d->disk->sectors - 1, 1)){
			return (u32)d->disk->cylinders * HEADS * d->disk->sectors;
		}
	}
	printf("Floppy: can't read the disk in drive %u\n", (unsigned)drive);
	return 0;
}

u32 fdc_blocks(u32 drive){
	if(drives[drive].formats == NULL){
		return 0;
	}
	lock_grab();
	motor_on(drive);
	u32 blocks = look_for_disk(drive) ? find_format(drive) : 0;
	drives[drive].used = now();
	lock_release();
	return blocks;
}

void fdc_idle(void){
	lock_grab();
	for(size_t i = 0; i < DRIVES; i++){
		if(drives[i].motor && now() - drives[i].used >= IDLE_TIME){
			drives[i].motor = false;
			dor &= ~DOR_MOTOR(i);
			outportb(FDC_DOR, dor);
		}
	}
	lock_release();
}

bool fdc_init(void){
	outportb(CMOS_INDEX, CMOS_FLOPPY);
	u8 cmos = inportb(CMOS_DATA);
	bool any = false;
	for(size_t i = 0; i < DRIVES; i++){
		u8 type = (i == 0) ? cmos >> 4 : cmos & 0xF;
		if(type != 0 && type < sizeof(types) / sizeof(types[0])){
			drives[i].formats = types[type];
			any = true;
		}else if(type != 0){
			printf("Floppy: can't use drive %u, which is type %u\n", (unsigned)i, type);
		}
	}
	if(!any || create_thread(count_irqs, NULL, 0x4000).id == 0){
		return false;
	}
	// (the first interrupt's lost if that thread isn't waiting yet: they're off until something is)
	return reset() || reset();
}

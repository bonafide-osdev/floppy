//              ---- main.c ----
// this source code (making up part of the floppy driver)
// is copyright 2008 John Hawthorn and ScottNZ LTD, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "stdio.h"
#include "sys/os.h"
#include "extra/threads.h"
#include "devmgr/devmgr.h"
#include "vfs/disk.h"

#include "floppy.h"

// Each disk that's put in a drive has an id of its own, so that VFS and FS drivers
// can't get another one's blocks
#define DISK_ID(drive, number) (((number) << 8) | (drive))

// Any of the packets that devmgr or VFS sends
union packet {
	devmgr_packet header; // (VFS's is the same)
	devmgr_driver_engine_connect engine;
	vfs_disk_read read;
	vfs_disk_fs_driver fs;
	char data[4096];
};

static cap_id vfs = { 0 }; // (once it has us)

static struct disk {
	u32 id;
	u32 blocks; // (0: there isn't one)
} disks[DRIVES];

static void tell_vfs(const struct disk *disk){
	const vfs_disk_register vdr = {
		.header = { VFS_DISK_REGISTER, sizeof(vdr) - sizeof(vfs_packet) },
		.localid = disk->id,
		.block_size = SECTOR,
		.blocks = disk->blocks,
		.readable = true,
		.writable = false, // (nothing can ask for that yet)
	};
	if(vfs.id != 0 && disk->blocks != 0 && !ipc_reply(vfs, (void *)&vdr, sizeof(vdr), NULL, 0)){
		printf("Floppy: couldn't talk to VFS\n");
	}
}

// See what's in a drive
static void find_disk(u32 drive){
	static u32 number = 0;
	disks[drive] = (struct disk){ DISK_ID(drive, ++number), fdc_blocks(drive) };
	if(disks[drive].blocks != 0){
		printf("Floppy: drive %u has a disk (%u KiB)\n", (unsigned)drive, (unsigned)(disks[drive].blocks * SECTOR / 1024));
	}
}

// (An FS driver only has a cap for us if VFS gave it one)
static void read_blocks(cap_id from, const vfs_disk_read *vdr){
	static union {
		vfs_disk_read_reply reply;
		char data[sizeof(vfs_disk_read_reply) + VFS_DISK_READ_MAX];
	} r;
	u32 count = vdr->count, drive = vdr->localid & 0xFF;
	bool changed = false;
	if(drive >= DRIVES || disks[drive].id != vdr->localid || count > VFS_DISK_READ_MAX / SECTOR
	   || vdr->block >= disks[drive].blocks || count > disks[drive].blocks - vdr->block){
		count = 0;
	}else if(!fdc_same_disk(drive)){
		changed = true;
		count = 0;
	}else if(!fdc_read(drive, vdr->block, count, r.reply.data)){
		printf("Floppy: couldn't read block %u of drive %u\n", (unsigned)vdr->block, (unsigned)drive);
		count = 0;
	}
	size_t size = sizeof(r.reply) + count * SECTOR;
	r.reply.header = (vfs_packet){ VFS_DISK_READ, size - sizeof(vfs_packet) };
	r.reply.localid = vdr->localid;
	r.reply.uid = vdr->uid;
	r.reply.count = count;
	if(!ipc_reply(from, &r, size, NULL, 0)){
		printf("Floppy: couldn't answer a read\n");
	}
	if(changed){
		printf("Floppy: drive %u's disk has been changed\n", (unsigned)drive);
		find_disk(drive);
		tell_vfs(&disks[drive]);
	}
}

static void idle(void *unused){
	(void)unused;
	while(1){
		thread_sleep(1000);
		fdc_idle();
	}
}

static bool start(void){
	if(!dma_init()){
		printf("Floppy: there's no memory for DMA\n"); // (NPM can't give it any)
		return false;
	}
	if(!fdc_init()){
		printf("Floppy: there aren't any drives\n");
		return false;
	}
	bool any = false;
	for(u32 i = 0; i < DRIVES; i++){
		find_disk(i);
		any = any || disks[i].blocks != 0;
	}
	if(!any){
		printf("Floppy: there's no disk\n");
	}
	create_thread(idle, NULL, 0x4000);
	return any;
}

int main(void){
	if(!devmgr_driv_init("Floppy", "DISK", "STORAGE")){
		printf("Floppy: FAILED TO INIT DevMgr\n");
		return 1;
	}
	if(start() && devmgr_dev_add_nonPnP(1) == 0){
		printf("Floppy: devmgr doesn't want the drives\n");
	}
	while(1){ // (loader and devmgr have caps for it, so it can't end)
		static union packet p;
		cap_id from = { CAP_ALL };
		size_t size = ipc_recv(&from, &p, sizeof(p), NULL, 0, true);
		if(size == 0){
			yield(); // (NPM's doesn't wait)
		}else if(from.id == devmgr_get_cap().id && size == sizeof(p.engine) && p.header.type == DEVMGR_DRIVER_ENGINE_CONNECT){
			vfs = p.engine.cap;
			for(u32 i = 0; i < DRIVES; i++){
				tell_vfs(&disks[i]);
			}
		}else if(size == sizeof(p.read) && p.header.type == VFS_DISK_READ){
			read_blocks(from, &p.read);
		}else if(size == sizeof(p.fs) && p.header.type == VFS_DISK_FS_DRIVER){
			printf("Floppy: an FS driver has disk 0x%x\n", (unsigned)p.fs.localid);
		}else{
			printf("Floppy: not sure what to do with 0x%x (%u bytes)\n", (unsigned)p.header.type, (unsigned)size);
		}
	}
}

#include "io.h"
#include "os.h"

void entry(void) {

  set_ipc_name("DISK-FLOPPY");

  while(1) i_give_up();
}

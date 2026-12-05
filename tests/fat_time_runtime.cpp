#include "ff.h"
static_assert(FF_FS_NORTC == 0, "Test the ARM callback configuration, not the host fixed-date fallback");
#ifdef OPENOSC_APPLICATION
#error "Retro-Go does not run the OpenOSC companion time service"
#endif
int main() { return get_fattime() == 0 ? 0 : 1; }

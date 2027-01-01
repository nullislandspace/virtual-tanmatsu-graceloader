// Build a kbelf builtin library from the loaded app.so in the emulator,
// mirroring tanmatsu-graceloader/main/app_builtin.c. See app_builtin.c.
#ifndef APP_BUILTIN_H
#define APP_BUILTIN_H

#include <stdbool.h>
#include "kbelf.h"

bool emu_build_app_builtin(kbelf_dyn dyn);
kbelf_builtin_lib const *emu_app_builtin(void);

#endif

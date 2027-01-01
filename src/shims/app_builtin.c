// Build a kbelf builtin library from the loaded app.so, so modules
// loaded by trap_graceloader_module_load can call into app.so.
// Mirrors tanmatsu-graceloader/main/app_builtin.c: built once after
// kbelf_dyn_load, appended after the trap builtin in module_shim.c,
// so own symbols > traps > app.so. The app instance stays loaded
// for the process lifetime, so harvested addresses stay valid.

#define KBELF_REVEAL_PRIVATE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kbelf.h"
#include "app_builtin.h"

static kbelf_builtin_lib app_builtin_storage;
static kbelf_builtin_sym *app_builtin_syms = NULL;
static bool app_builtin_ready = false;

kbelf_builtin_lib const *emu_app_builtin(void) {
    return app_builtin_ready ? &app_builtin_storage : NULL;
}

bool emu_build_app_builtin(kbelf_dyn dyn) {
    if (!dyn || !dyn->exec_inst || !dyn->exec_file)
        return false;
    kbelf_inst inst = dyn->exec_inst;
    if (!inst->dynsym || !inst->dynstr || !inst->dynsym_len)
        return false;

    kbelf_builtin_sym *syms = NULL;
    size_t count = 0, cap = 0;

    for (kbelf_addr i = 1; i < inst->dynsym_len; i++) {
        kbelf_symentry sym = {0};
        if (!kbelfx_copy_from_user(inst, &sym, inst->dynsym + i * sizeof(kbelf_symentry), sizeof(kbelf_symentry)))
            break;
        if (sym.section == SHN_UNDEF)
            continue;
        if (KBELF_ST_BIND(sym.info) == STB_LOCAL)
            continue;
        ptrdiff_t len = kbelfx_strlen_from_user(inst, inst->dynstr + sym.name_index);
        if (len <= 0)
            continue;
        char *name = malloc((size_t)len + 1);
        if (!name)
            goto fail;
        if (!kbelfx_copy_from_user(inst, name, inst->dynstr + sym.name_index, (size_t)len + 1) || name[len]) {
            free(name);
            continue;
        }
        kbelf_addr value = (sym.section == SHN_ABS) ? sym.value : kbelf_inst_getvaddr(inst, sym.value);
        if (!value) {
            free(name);
            continue;
        }
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 64;
            kbelf_builtin_sym *next = realloc(syms, ncap * sizeof(*next));
            if (!next) {
                free(name);
                goto fail;
            }
            syms = next;
            cap = ncap;
        }
        syms[count].name = name;
        syms[count].vaddr = (size_t)value;
        count++;
    }
    if (!syms || !count)
        goto fail;
    app_builtin_syms = syms;
    app_builtin_storage.path = dyn->exec_file->path;
    app_builtin_storage.symbols_len = count;
    app_builtin_storage.symbols = app_builtin_syms;
    app_builtin_ready = true;
    fprintf(stderr, "app builtin built from %s: %zu symbols\n", app_builtin_storage.path, count);
    return true;

fail:
    for (size_t i = 0; i < count; i++)
        free((char *)syms[i].name);
    free(syms);
    app_builtin_ready = false;
    fprintf(stderr, "failed to build app builtin for %s\n", dyn->exec_file ? dyn->exec_file->path : "(null)");
    return false;
}

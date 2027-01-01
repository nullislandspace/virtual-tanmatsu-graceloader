// Dynamic modules for apps in the emulator: graceloader_module_load /
// graceloader_module_entrypoint / graceloader_module_unload, mirroring
// main/module.c on the real graceloader. A module is another ELF shared
// object built like app.so; it is loaded with kbelf's file/instance/
// relocation API directly, not kbelf_dyn -- kbelf_dyn only runs init/fini
// for DT_NEEDED libraries, so a module's own .init_array/.fini_array
// (itself the "executable") would never run. Relocation resolves the
// module's only DT_NEEDED (liball.so) against the same builtin trap
// library app.so uses, then against the app.so builtin built by
// app_builtin.c after kbelf_dyn_load (so a module can call into
// app.so). A module still cannot call into another module: its
// undefined symbols resolve only against its own code, the traps
// and app.so.
//
// The handle handed back to the guest lives in guest memory
// (guest_mem_calloc), like FreeRTOS handles: guest registers are 32
// bits, so a host-heap pointer would be truncated. The guest only ever
// passes the handle back; it never dereferences it, so the host can
// store its 64-bit kbelf_file/kbelf_inst pointers inside it directly.
// Guest-memory segments are never reclaimed on unload (kbelfx_seg_free
// is a no-op bump allocator), matching how app.so itself is never
// unloaded until the process exits.

#include <stdio.h>
#include <string.h>

#include "cpu.h"
#include "fsroot.h"
#include "guest_mem.h"
#include "kbelf.h"
#include "trap.h"
#include "app_builtin.h"

typedef struct {
    kbelf_file file;
    kbelf_inst  inst;
    bool        unloading;
} module_handle_t;

static void run_forward(cpu_t *cpu, kbelf_inst inst, size_t (*len_fn)(kbelf_inst), kbelf_addr (*get_fn)(kbelf_inst, size_t)) {
    size_t len = len_fn(inst);
    for (size_t i = 0; i < len; i++) {
        kbelf_addr addr = get_fn(inst, i);
        if (addr)
            cpu_call_guest(cpu, addr, 0, NULL);
    }
}

// Fini in the reverse order of init: kbelf_inst_fini_get returns
// fini_func first, then .fini_array in order, so walking it backwards
// runs .fini_array reversed, then fini_func last.
static void run_fini_reverse(cpu_t *cpu, kbelf_inst inst) {
    size_t len = kbelf_inst_fini_len(inst);
    for (size_t i = len; i > 0; i--) {
        kbelf_addr addr = kbelf_inst_fini_get(inst, i - 1);
        if (addr)
            cpu_call_guest(cpu, addr, 0, NULL);
    }
}

void trap_graceloader_module_load(cpu_t *cpu) {
    char const *guest_path = (char const *)arg_ptr(cpu, 0);
    void **out = (void **)arg_ptr(cpu, 1);
    if (guest_path == NULL || out == NULL) {
        ret_u32(cpu, 0);
        return;
    }
    *out = NULL;

    char host_buf[1024];
    char const *host_path = fsroot_translate(guest_path, host_buf, sizeof(host_buf));

    kbelf_file file = kbelf_file_open(host_path, NULL);
    if (file == NULL) {
        fprintf(stderr, "graceloader_module_load: failed to open %s\n", guest_path);
        ret_u32(cpu, 0);
        return;
    }
    kbelf_inst inst = kbelf_inst_load(file, 0);
    if (inst == NULL) {
        fprintf(stderr, "graceloader_module_load: failed to load %s\n", guest_path);
        kbelf_file_close(file);
        ret_u32(cpu, 0);
        return;
    }

    // Host caches are coherent, so no cache sync is needed around
    // relocation (kbelfx_cache_sync is a no-op here).
    kbelf_reloc reloc = kbelf_reloc_create();
    bool ok = reloc != NULL;
    if (ok) {
        for (size_t i = 0; i < kbelfx_builtin_libs_len; i++)
            ok = kbelf_reloc_add_builtin(reloc, kbelfx_builtin_libs[i]) && ok;
        // Last: app.so builtin, so own symbols > traps > app.so.
        kbelf_builtin_lib const *app_lib = emu_app_builtin();
        if (app_lib)
            ok = kbelf_reloc_add_builtin(reloc, app_lib) && ok;
        ok = kbelf_reloc_add(reloc, file, inst) && ok;
        ok = kbelf_reloc_perform(reloc) && ok;
        kbelf_reloc_destroy(reloc);
    }
    if (!ok) {
        fprintf(stderr, "graceloader_module_load: relocation failed for %s\n", guest_path);
        kbelf_inst_unload(inst);
        kbelf_file_close(file);
        ret_u32(cpu, 0);
        return;
    }

    run_forward(cpu, inst, kbelf_inst_preinit_len, kbelf_inst_preinit_get);
    run_forward(cpu, inst, kbelf_inst_init_len, kbelf_inst_init_get);

    module_handle_t *handle = guest_mem_calloc(sizeof(*handle), _Alignof(module_handle_t));
    if (handle == NULL) {
        fprintf(stderr, "graceloader_module_load: out of guest memory for %s\n", guest_path);
        kbelf_inst_unload(inst);
        kbelf_file_close(file);
        ret_u32(cpu, 0);
        return;
    }
    handle->file      = file;
    handle->inst      = inst;
    handle->unloading = false;
    *out = handle;
    ret_u32(cpu, 1);
}

void trap_graceloader_module_entrypoint(cpu_t *cpu) {
    module_handle_t *handle = (module_handle_t *)arg_ptr(cpu, 0);
    if (handle == NULL || handle->unloading || handle->inst == NULL) {
        ret_u32(cpu, 0);
        return;
    }
    ret_u32(cpu, kbelf_inst_entrypoint(handle->inst));
}

void trap_graceloader_module_unload(cpu_t *cpu) {
    module_handle_t *handle = (module_handle_t *)arg_ptr(cpu, 0);
    if (handle == NULL || handle->unloading || handle->inst == NULL)
        return;
    // Guard against a reentrant unload from a fini function.
    handle->unloading = true;
    run_fini_reverse(cpu, handle->inst);
    kbelf_inst_unload(handle->inst);
    if (handle->file)
        kbelf_file_close(handle->file);
    guest_mem_free(handle);
}

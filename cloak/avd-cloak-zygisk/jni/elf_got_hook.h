#pragma once

#include <stdint.h>

namespace cloak {

struct GotHookEntry {
    const char *symbol;
    void *replacement;
    void **original_out;
};

// Patches GOT/PLT slots inside any already-loaded ELF whose pathname starts with
// `path_prefix` (e.g. "/data/app/") and matches the supplied hook table.
void patch_loaded_elfs_with_prefix(const char *path_prefix,
                                   const GotHookEntry *entries,
                                   int num_entries);

// Invokes `cb(sym_name)` for each symbol in `symbols[0..num_symbols)` that is
// actually imported in the ELF loaded at `path` (checking .rela.plt and .rela.dyn).
using SymbolMatchFn = void (*)(const char *symbol, int index, void *user);
void visit_imported_symbols_for_path(const char *path,
                                     const char *const *symbols,
                                     int num_symbols,
                                     SymbolMatchFn cb,
                                     void *user);

}  // namespace cloak

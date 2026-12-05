#include "elf_got_hook.h"

#include <elf.h>
#include <link.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

namespace cloak {

namespace {

struct CallbackCtx {
    const char *path_prefix;
    const GotHookEntry *entries;
    int num_entries;
    uintptr_t page_size;
};

bool write_got_slot(void **slot, void *new_val, uintptr_t page_size) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(slot);
    uintptr_t page_start = addr & ~(page_size - 1);
    if (mprotect(reinterpret_cast<void *>(page_start), page_size, PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
    *slot = new_val;
    __builtin___clear_cache(reinterpret_cast<char *>(addr),
                            reinterpret_cast<char *>(addr + sizeof(void *)));
    return true;
}

void process_rel_table(uintptr_t base,
                       const ElfW(Rela) *rela,
                       size_t rela_bytes,
                       const ElfW(Sym) *symtab,
                       const char *strtab,
                       const GotHookEntry *entries,
                       int num_entries,
                       uintptr_t page_size) {
    if (!rela || rela_bytes == 0) return;
    size_t count = rela_bytes / sizeof(ElfW(Rela));
    for (size_t i = 0; i < count; ++i) {
#if defined(__x86_64__)
        uint32_t r_type = ELF64_R_TYPE(rela[i].r_info);
        uint32_t r_sym = ELF64_R_SYM(rela[i].r_info);
        if (r_type != R_X86_64_JUMP_SLOT && r_type != R_X86_64_GLOB_DAT) continue;
#elif defined(__aarch64__)
        uint32_t r_type = ELF64_R_TYPE(rela[i].r_info);
        uint32_t r_sym = ELF64_R_SYM(rela[i].r_info);
        if (r_type != R_AARCH64_JUMP_SLOT && r_type != R_AARCH64_GLOB_DAT) continue;
#else
        continue;
#endif
        if (r_sym == 0) continue;
        const char *sym_name = strtab + symtab[r_sym].st_name;
        if (!sym_name || !sym_name[0]) continue;

        for (int j = 0; j < num_entries; ++j) {
            if (strcmp(sym_name, entries[j].symbol) == 0) {
                void **slot = reinterpret_cast<void **>(base + rela[i].r_offset);
                void *cur = *slot;
                if (cur != entries[j].replacement) {
                    if (entries[j].original_out && *entries[j].original_out == nullptr) {
                        *entries[j].original_out = cur;
                    }
                    write_got_slot(slot, entries[j].replacement, page_size);
                }
                break;
            }
        }
    }
}

int dl_cb(struct dl_phdr_info *info, size_t, void *data) {
    auto *ctx = static_cast<CallbackCtx *>(data);
    if (!info->dlpi_name ||
        strncmp(info->dlpi_name, ctx->path_prefix, strlen(ctx->path_prefix)) != 0) {
        return 0;
    }

    const ElfW(Dyn) *dyn = nullptr;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = reinterpret_cast<const ElfW(Dyn) *>(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) return 0;

    const ElfW(Sym) *symtab = nullptr;
    const char *strtab = nullptr;
    const ElfW(Rela) *jmprel = nullptr;
    const ElfW(Rela) *rela = nullptr;
    size_t jmprel_sz = 0;
    size_t rela_sz = 0;
    bool plt_is_rela = false;

    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; ++d) {
        switch (d->d_tag) {
            case DT_SYMTAB:
                symtab = reinterpret_cast<const ElfW(Sym) *>(info->dlpi_addr + d->d_un.d_ptr);
                break;
            case DT_STRTAB:
                strtab = reinterpret_cast<const char *>(info->dlpi_addr + d->d_un.d_ptr);
                break;
            case DT_JMPREL:
                jmprel = reinterpret_cast<const ElfW(Rela) *>(info->dlpi_addr + d->d_un.d_ptr);
                break;
            case DT_PLTRELSZ:
                jmprel_sz = d->d_un.d_val;
                break;
            case DT_PLTREL:
                plt_is_rela = (d->d_un.d_val == DT_RELA);
                break;
            case DT_RELA:
                rela = reinterpret_cast<const ElfW(Rela) *>(info->dlpi_addr + d->d_un.d_ptr);
                break;
            case DT_RELASZ:
                rela_sz = d->d_un.d_val;
                break;
            default:
                break;
        }
    }
    if (!symtab || !strtab) return 0;
    if (plt_is_rela && jmprel) {
        process_rel_table(info->dlpi_addr, jmprel, jmprel_sz, symtab, strtab,
                          ctx->entries, ctx->num_entries, ctx->page_size);
    }
    if (rela) {
        process_rel_table(info->dlpi_addr, rela, rela_sz, symtab, strtab,
                          ctx->entries, ctx->num_entries, ctx->page_size);
    }
    return 0;
}

}  // namespace

void patch_loaded_elfs_with_prefix(const char *path_prefix,
                                   const GotHookEntry *entries,
                                   int num_entries) {
    long ps = sysconf(_SC_PAGESIZE);
    CallbackCtx ctx{
        path_prefix,
        entries,
        num_entries,
        static_cast<uintptr_t>(ps > 0 ? ps : 4096),
    };
    dl_iterate_phdr(dl_cb, &ctx);
}

namespace {

struct VisitCtx {
    const char *target_path;
    const char *const *symbols;
    int num_symbols;
    SymbolMatchFn cb;
    void *user;
    bool *matched;
};

void scan_rela_matches(const ElfW(Rela) *rela,
                       size_t rela_bytes,
                       const ElfW(Sym) *symtab,
                       const char *strtab,
                       VisitCtx *ctx) {
    if (!rela || rela_bytes == 0) return;
    size_t count = rela_bytes / sizeof(ElfW(Rela));
    for (size_t i = 0; i < count; ++i) {
#if defined(__x86_64__)
        uint32_t r_type = ELF64_R_TYPE(rela[i].r_info);
        uint32_t r_sym = ELF64_R_SYM(rela[i].r_info);
        if (r_type != R_X86_64_JUMP_SLOT && r_type != R_X86_64_GLOB_DAT) continue;
#elif defined(__aarch64__)
        uint32_t r_type = ELF64_R_TYPE(rela[i].r_info);
        uint32_t r_sym = ELF64_R_SYM(rela[i].r_info);
        if (r_type != R_AARCH64_JUMP_SLOT && r_type != R_AARCH64_GLOB_DAT) continue;
#else
        continue;
#endif
        if (r_sym == 0) continue;
        const char *sym_name = strtab + symtab[r_sym].st_name;
        if (!sym_name || !sym_name[0]) continue;
        for (int j = 0; j < ctx->num_symbols; ++j) {
            if (!ctx->matched[j] && strcmp(sym_name, ctx->symbols[j]) == 0) {
                ctx->matched[j] = true;
                ctx->cb(ctx->symbols[j], j, ctx->user);
            }
        }
    }
}

int visit_cb(struct dl_phdr_info *info, size_t, void *data) {
    auto *ctx = static_cast<VisitCtx *>(data);
    if (!info->dlpi_name || strcmp(info->dlpi_name, ctx->target_path) != 0) return 0;

    const ElfW(Dyn) *dyn = nullptr;
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = reinterpret_cast<const ElfW(Dyn) *>(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
            break;
        }
    }
    if (!dyn) return 1;

    const ElfW(Sym) *symtab = nullptr;
    const char *strtab = nullptr;
    const ElfW(Rela) *jmprel = nullptr;
    const ElfW(Rela) *rela = nullptr;
    size_t jmprel_sz = 0;
    size_t rela_sz = 0;
    bool plt_is_rela = false;

    for (const ElfW(Dyn) *d = dyn; d->d_tag != DT_NULL; ++d) {
        switch (d->d_tag) {
            case DT_SYMTAB:
                symtab = reinterpret_cast<const ElfW(Sym) *>(info->dlpi_addr + d->d_un.d_ptr);
                break;
            case DT_STRTAB:
                strtab = reinterpret_cast<const char *>(info->dlpi_addr + d->d_un.d_ptr);
                break;
            case DT_JMPREL:
                jmprel = reinterpret_cast<const ElfW(Rela) *>(info->dlpi_addr + d->d_un.d_ptr);
                break;
            case DT_PLTRELSZ:
                jmprel_sz = d->d_un.d_val;
                break;
            case DT_PLTREL:
                plt_is_rela = (d->d_un.d_val == DT_RELA);
                break;
            case DT_RELA:
                rela = reinterpret_cast<const ElfW(Rela) *>(info->dlpi_addr + d->d_un.d_ptr);
                break;
            case DT_RELASZ:
                rela_sz = d->d_un.d_val;
                break;
            default:
                break;
        }
    }
    if (symtab && strtab) {
        if (plt_is_rela && jmprel) scan_rela_matches(jmprel, jmprel_sz, symtab, strtab, ctx);
        if (rela) scan_rela_matches(rela, rela_sz, symtab, strtab, ctx);
    }
    return 1;
}

}  // namespace

void visit_imported_symbols_for_path(const char *path,
                                     const char *const *symbols,
                                     int num_symbols,
                                     SymbolMatchFn cb,
                                     void *user) {
    if (!path || !symbols || num_symbols <= 0 || num_symbols > 64) return;
    bool matched[64] = {};
    VisitCtx ctx{path, symbols, num_symbols, cb, user, matched};
    dl_iterate_phdr(visit_cb, &ctx);
}

}  // namespace cloak

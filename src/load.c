/* A small linker for the object files of macOS on ARM. See load.h. */
#include "load.h"

#if CAN_LOAD

#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/arm64/reloc.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define FILES 4

typedef struct {
    const char *bytes;
    size_t size;
    const struct section_64 *section;
    uint32_t nsections;
    const struct nlist_64 *symbol;
    uint32_t nsymbols;
    const char *names;
    uint32_t names_size;
    uint64_t *at;   /* where each section is now, or 0 if it is left out */
    uint64_t *got;  /* a place for the address of each symbol */
    uint32_t *stub; /* and four instructions that jump to it */
} File;

typedef struct {
    File file[FILES];
    int n;
    char *code, *data;
    size_t code_size, data_size;
} Load;

static bool inside(const File *f, uint64_t offset, uint64_t size) { return offset <= f->size && size <= f->size - offset; }

/* Finds the parts of a file. */
static bool read_file(File *f) {
    const struct mach_header_64 *head = (const void *)f->bytes;
    if (!inside(f, 0, sizeof *head) || head->magic != MH_MAGIC_64 || head->cputype != CPU_TYPE_ARM64 ||
        head->filetype != MH_OBJECT || !inside(f, sizeof *head, head->sizeofcmds))
        return false;
    const char *p = f->bytes + sizeof *head;
    for (uint32_t i = 0; i < head->ncmds; i++) {
        const struct load_command *c = (const void *)p;
        if (c->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *segment = (const void *)p;
            f->section = (const void *)(segment + 1);
            f->nsections = segment->nsects;
        } else if (c->cmd == LC_SYMTAB) {
            const struct symtab_command *table = (const void *)p;
            if (!inside(f, table->symoff, (uint64_t)table->nsyms * sizeof *f->symbol) || !inside(f, table->stroff, table->strsize)) return false;
            f->symbol = (const void *)(f->bytes + table->symoff);
            f->nsymbols = table->nsyms;
            f->names = f->bytes + table->stroff;
            f->names_size = table->strsize;
        }
        p += c->cmdsize;
    }
    return f->section && f->symbol;
}

static bool is_zeros(const struct section_64 *s) { return (s->flags & SECTION_TYPE) == S_ZEROFILL; }
static bool is_code(const struct section_64 *s) { return !strncmp(s->segname, "__TEXT", 16); }
/* What is only there for debuggers and for exceptions. */
static bool is_needed(const struct section_64 *s) {
    return strncmp(s->segname, "__LD", 16) && strncmp(s->segname, "__DWARF", 16) && strncmp(s->sectname, "__eh_frame", 16);
}
static size_t round_up(size_t n, size_t to) { return (n + to - 1) & ~(to - 1); }

/* Gives every part its place. The code cannot be written to later, so it has
 * pages of its own. */
static bool place(Load *l) {
    size_t size[2] = {0, 0};
    for (int turn = 0; turn < 2; turn++) {
        if (turn) {
            size_t page = (size_t)getpagesize();
            l->code_size = round_up(size[0], page);
            l->data_size = round_up(size[1], page);
            l->code = mmap(NULL, l->code_size + l->data_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (l->code == MAP_FAILED) return false;
            l->data = l->code + l->code_size;
            size[0] = size[1] = 0;
        }
        for (int k = 0; k < l->n; k++) {
            File *f = &l->file[k];
            for (uint32_t i = 0; i < f->nsections; i++) {
                const struct section_64 *s = &f->section[i];
                if (!is_needed(s)) continue;
                size_t *end = &size[!is_code(s)];
                if (s->align > 12 || (!is_zeros(s) && !inside(f, s->offset, s->size))) return false;
                *end = round_up(*end, (size_t)1 << s->align);
                if (turn) {
                    char *to = (is_code(s) ? l->code : l->data) + *end;
                    f->at[i] = (uint64_t)to;
                    if (!is_zeros(s)) memcpy(to, f->bytes + s->offset, s->size);
                }
                *end += s->size;
            }
            for (int j = 0; j < 2; j++) size[j] = round_up(size[j], 16);
            if (turn) f->stub = (uint32_t *)(l->code + size[0]), f->got = (uint64_t *)(l->data + size[1]);
            size[0] += (size_t)f->nsymbols * 16;
            size[1] += (size_t)f->nsymbols * 8;
        }
    }
    return true;
}

static const char *name_of(const File *f, const struct nlist_64 *s) { return s->n_un.n_strx < f->names_size ? f->names + s->n_un.n_strx : ""; }

/* The address of a symbol that a file has itself, or 0. */
static uint64_t own_address(const File *f, const struct nlist_64 *s) {
    if ((s->n_type & N_TYPE) != N_SECT || !s->n_sect || s->n_sect > f->nsections || !f->at[s->n_sect - 1]) return 0;
    return f->at[s->n_sect - 1] + s->n_value - f->section[s->n_sect - 1].addr;
}
static uint64_t public_address(const Load *l, const char *name) {
    for (int k = 0; k < l->n; k++)
        for (uint32_t i = 0; i < l->file[k].nsymbols; i++) {
            const struct nlist_64 *s = &l->file[k].symbol[i];
            if (!(s->n_type & N_STAB) && s->n_type & N_EXT && (s->n_type & N_TYPE) == N_SECT && !strcmp(name_of(&l->file[k], s), name))
                return own_address(&l->file[k], s);
        }
    return *name == '_' ? (uint64_t)dlsym(RTLD_DEFAULT, name + 1) : 0;
}
static bool find_symbols(const Load *l, const File *f) {
    for (uint32_t i = 0; i < f->nsymbols; i++) {
        const struct nlist_64 *s = &f->symbol[i];
        if (s->n_type & N_STAB) continue;
        bool elsewhere = (s->n_type & N_TYPE) == N_UNDF;
        if (elsewhere && s->n_value) return false; /* one that the linker makes room for */
        f->got[i] = elsewhere ? public_address(l, name_of(f, s)) : own_address(f, s);
        if (elsewhere && !f->got[i]) return false;
        const uint32_t jump[2] = {0x58000050, 0xd61f0200}; /* ldr x16, #8; br x16 */
        memcpy(&f->stub[i * 4], jump, 8);
        memcpy(&f->stub[i * 4 + 2], &f->got[i], 8);
    }
    return true;
}

/* The distance between the pages of two addresses, for adrp. */
static bool put_page(uint32_t *ins, uint64_t to) {
    int64_t pages = (int64_t)(to >> 12) - (int64_t)((uint64_t)ins >> 12);
    if (pages < -(1 << 20) || pages >= 1 << 20) return false;
    *ins = (*ins & 0x9f00001f) | ((uint32_t)pages & 3) << 29 | ((uint32_t)(pages >> 2) & 0x7ffff) << 5;
    return true;
}
/* The place in its page, for add and for loads and stores, which count in units
 * of their own size. */
static bool put_offset(uint32_t *ins, uint64_t to) {
    uint32_t offset = to & 0xfff, shift = 0;
    if ((*ins & 0x3b000000) == 0x39000000) {
        shift = *ins >> 30;
        if (!shift && (*ins & 0x04800000) == 0x04800000) shift = 4;
    }
    if (offset & ((1u << shift) - 1)) return false;
    *ins = (*ins & 0xffc003ff) | offset >> shift << 10;
    return true;
}

/* Fills in the addresses that a section has in it. */
static bool link_section(const File *f, uint32_t number) {
    const struct section_64 *section = &f->section[number];
    if (!inside(f, section->reloff, (uint64_t)section->nreloc * sizeof(struct relocation_info))) return false;
    const struct relocation_info *r = (const void *)(f->bytes + section->reloff);
    int64_t more = 0;
    uint64_t minus = 0;
    for (uint32_t i = 0; i < section->nreloc; i++, r++) {
        if (r->r_type == ARM64_RELOC_ADDEND) {
            more = (int32_t)(r->r_symbolnum << 8) >> 8;
            continue;
        }
        if (r->r_address < 0 || (uint64_t)r->r_address + 4 > section->size) return false;
        char *place = (char *)f->at[number] + r->r_address;
        uint32_t *ins = (uint32_t *)(void *)place, k = r->r_symbolnum;
        if (r->r_extern ? k >= f->nsymbols || !f->got[k] : r->r_type != ARM64_RELOC_UNSIGNED || !k || k > f->nsections || !f->at[k - 1])
            return false;
        uint64_t to = r->r_extern ? f->got[k] : f->at[k - 1] - f->section[k - 1].addr;
        bool good = true;
        switch (r->r_type) {
        case ARM64_RELOC_SUBTRACTOR:
            minus = to;
            continue;
        case ARM64_RELOC_UNSIGNED:
            if (r->r_length == 3) {
                uint64_t v;
                if ((uint64_t)r->r_address + 8 > section->size) return false;
                memcpy(&v, place, 8);
                v += to - minus;
                memcpy(place, &v, 8);
            } else if (r->r_length == 2 && minus) {
                uint32_t v;
                memcpy(&v, place, 4);
                v += (uint32_t)(to - minus);
                memcpy(place, &v, 4);
            } else {
                return false;
            }
            minus = 0;
            break;
        case ARM64_RELOC_BRANCH26: {
            int64_t far = (int64_t)(to + (uint64_t)more - (uint64_t)place);
            if (far < -(1 << 27) || far >= 1 << 27) far = (char *)&f->stub[k * 4] - place;
            *ins = (*ins & 0xfc000000) | ((uint32_t)(far >> 2) & 0x3ffffff);
            break;
        }
        case ARM64_RELOC_PAGE21: good = put_page(ins, to + (uint64_t)more); break;
        case ARM64_RELOC_PAGEOFF12: good = put_offset(ins, to + (uint64_t)more); break;
        case ARM64_RELOC_GOT_LOAD_PAGE21: good = put_page(ins, (uint64_t)&f->got[k]); break;
        case ARM64_RELOC_GOT_LOAD_PAGEOFF12: good = put_offset(ins, (uint64_t)&f->got[k]); break;
        default: return false;
        }
        if (!good) return false;
        more = 0;
    }
    return true;
}

void *load_objects(const ObjectFile *files, int n, const char *name) {
    Load l = {.n = n, .code = MAP_FAILED};
    uint64_t entry = 0;
    bool good = n <= FILES;
    for (int k = 0; good && k < n; k++) {
        File *f = &l.file[k];
        f->bytes = files[k].bytes;
        f->size = files[k].size;
        good = read_file(f) && (f->at = calloc(f->nsections, sizeof *f->at));
    }
    good = good && place(&l);
    for (int k = 0; good && k < n; k++) good = find_symbols(&l, &l.file[k]);
    for (int k = 0; good && k < n; k++)
        for (uint32_t i = 0; good && i < l.file[k].nsections; i++)
            if (l.file[k].at[i]) good = link_section(&l.file[k], i);
    if (good) entry = public_address(&l, name);
    for (int k = 0; k < n && k < FILES; k++) free(l.file[k].at);
    if (entry && mprotect(l.code, l.code_size, PROT_READ | PROT_EXEC) == 0) {
        sys_icache_invalidate(l.code, l.code_size);
        return (void *)entry;
    }
    if (l.code != MAP_FAILED) munmap(l.code, l.code_size + l.data_size);
    return NULL;
}

#else

void *load_objects(const ObjectFile *files, int n, const char *name) {
    (void)files, (void)n, (void)name;
    return NULL;
}

#endif

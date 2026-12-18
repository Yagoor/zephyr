/*
 * Copyright (c) 2026 The Zephyr Project Contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Loads the embedded CPU SW into the runner on hosts without ELF (macOS).
 *
 * The embedded SW is built as an AArch64 ELF shared object with its own toolchain and linker
 * script, and embedded in the runner executable as the section __DATA,__nsi_cpu0_sw. At start
 * up this maps it, applies its relocations, binds its imports to the runner's symbols, and the
 * nsif_cpu0_*() hooks then call into it.
 */

#ifdef __APPLE__

#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "nsi_cpu_if.h"
#include "nsi_tracing.h"

/** The Mach-O section the runner link puts the embedded SW in. */
#define NSI_SW_SEGMENT "__DATA"
/** Its name. */
#define NSI_SW_SECTION "__nsi_cpu0_sw"

/* The ELF64 subset needed here (System V gABI; ELF for the Arm 64-bit Architecture). */

/** ELF file header. */
typedef struct {
	unsigned char e_ident[16]; /**< magic, class, data encoding */
	uint16_t e_type;           /**< ET_DYN for a shared object */
	uint16_t e_machine;        /**< EM_AARCH64 */
	uint32_t e_version;        /**< 1 */
	uint64_t e_entry;          /**< unused */
	uint64_t e_phoff;          /**< program header table offset */
	uint64_t e_shoff;          /**< section header table offset */
	uint32_t e_flags;          /**< unused */
	uint16_t e_ehsize;         /**< unused */
	uint16_t e_phentsize;      /**< program header size */
	uint16_t e_phnum;          /**< program headers */
	uint16_t e_shentsize;      /**< section header size */
	uint16_t e_shnum;          /**< section headers */
	uint16_t e_shstrndx;       /**< unused */
} elf64_ehdr_t;

/** ELF program header. */
typedef struct {
	uint32_t p_type;   /**< PT_* */
	uint32_t p_flags;  /**< PF_* */
	uint64_t p_offset; /**< in the file */
	uint64_t p_vaddr;  /**< in memory, from the load base */
	uint64_t p_paddr;  /**< unused */
	uint64_t p_filesz; /**< octets in the file */
	uint64_t p_memsz;  /**< octets in memory, the rest zero */
	uint64_t p_align;  /**< unused */
} elf64_phdr_t;

/** ELF section header. */
typedef struct {
	uint32_t sh_name;      /**< unused */
	uint32_t sh_type;      /**< SHT_* */
	uint64_t sh_flags;     /**< unused */
	uint64_t sh_addr;      /**< unused */
	uint64_t sh_offset;    /**< in the file */
	uint64_t sh_size;      /**< octets */
	uint32_t sh_link;      /**< SHT_SYMTAB: its string table's index */
	uint32_t sh_info;      /**< unused */
	uint64_t sh_addralign; /**< unused */
	uint64_t sh_entsize;   /**< entry size */
} elf64_shdr_t;

/** ELF dynamic section entry. */
typedef struct {
	int64_t d_tag;  /**< DT_* */
	uint64_t d_val; /**< value or address */
} elf64_dyn_t;

/** ELF relocation with addend. */
typedef struct {
	uint64_t r_offset; /**< where, from the load base */
	uint64_t r_info;   /**< symbol index and type */
	int64_t r_addend;  /**< addend */
} elf64_rela_t;

/** ELF symbol. */
typedef struct {
	uint32_t st_name;       /**< in the string table */
	unsigned char st_info;  /**< binding and type */
	unsigned char st_other; /**< visibility */
	uint16_t st_shndx;      /**< section; 0: undefined */
	uint64_t st_value;      /**< address, from the load base */
	uint64_t st_size;       /**< unused */
} elf64_sym_t;

#define ET_DYN        3   /**< shared object */
#define EM_AARCH64    183 /**< machine */
#define PT_LOAD       1   /**< a loadable segment */
#define PT_DYNAMIC    2   /**< the dynamic section */
#define PT_TLS        7   /**< thread-local storage, not supported */
#define PF_X          1   /**< executable segment */
#define SHT_SYMTAB    2   /**< the full symbol table */
#define DT_NULL       0   /**< end of the dynamic section */
#define DT_PLTRELSZ   2   /**< octets of PLT relocations */
#define DT_STRTAB     5   /**< dynamic string table */
#define DT_SYMTAB     6   /**< dynamic symbol table */
#define DT_RELA       7   /**< relocations */
#define DT_RELASZ     8   /**< their octets */
#define DT_INIT       12  /**< initialization function, not supported */
#define DT_INIT_ARRAY 25  /**< initialization functions, not supported */
#define DT_JMPREL     23  /**< PLT relocations */

#define R_AARCH64_ABS64     257  /**< S + A */
#define R_AARCH64_GLOB_DAT  1025 /**< S + A, a GOT entry */
#define R_AARCH64_JUMP_SLOT 1026 /**< S + A, a PLT entry */
#define R_AARCH64_RELATIVE  1027 /**< base + A */

/** A relocation's type. */
#define ELF64_R_TYPE(i) ((uint32_t)(i))
/** A relocation's symbol. */
#define ELF64_R_SYM(i)  ((uint32_t)((i) >> 32))

/** posix_arch_if.c's nsi_print_string() kinds. */
enum {
	NSI_PRINT_TRACE,
	NSI_PRINT_WARNING,
	NSI_PRINT_ERROR_AND_EXIT,
};

/** The embedded SW's file image, in the runner executable. */
static const uint8_t *sw_file;
/** Where it is mapped. */
static uint8_t *sw_base;

/** The embedded SW's nsif_cpu0_pre_cmdline_hooks(), or NULL. */
static void (*sw_pre_cmdline_hooks)(void);
/** Its nsif_cpu0_pre_hw_init_hooks(), or NULL. */
static void (*sw_pre_hw_init_hooks)(void);
/** Its nsif_cpu0_boot(), or NULL. */
static void (*sw_boot)(void);
/** Its nsif_cpu0_cleanup(), or NULL. */
static int (*sw_cleanup)(void);
/** Its nsif_cpu0_irq_raised(), or NULL. */
static void (*sw_irq_raised)(void);
/** Its nsif_cpu0_irq_raised_from_sw(), or NULL. */
static void (*sw_irq_raised_from_sw)(void);
/** Its nsif_cpu0_test_hook(), or NULL. */
static int (*sw_test_hook)(void *p);

/* Runner functions the embedded SW calls whose host ABI differs from AAPCS64. */

/**
 * @brief Print a message the embedded SW formatted (posix_arch_if.c): it cannot pass the
 * runner a va_list, whose layout differs.
 *
 * @param kind NSI_PRINT_*.
 * @param str  The message.
 */
void nsi_print_string(int kind, const char *str)
{
	switch (kind) {
	case NSI_PRINT_ERROR_AND_EXIT:
		nsi_print_error_and_exit("%s", str);
	case NSI_PRINT_WARNING:
		nsi_print_warning("%s", str);
		break;
	default:
		nsi_print_trace("%s", str);
		break;
	}
}

void hwtimer_set_real_time_mode(bool new_rt);

/**
 * @brief hwtimer_set_real_time_mode() for the embedded SW: AAPCS64 leaves a bool argument's
 * upper bits undefined, macOS's ABI wants them zero.
 *
 * @param new_rt The bool, in its low octet.
 */
static void sw_hwtimer_set_real_time_mode(unsigned int new_rt)
{
	hwtimer_set_real_time_mode((new_rt & UINT8_MAX) != 0);
}

/**
 * @brief The runner symbol an import of the embedded SW binds to.
 *
 * @param name The symbol.
 *
 * @return Its address; exits if there is none.
 */
static void *runner_symbol(const char *name)
{
	void *addr;

	if (strcmp(name, "hwtimer_set_real_time_mode") == 0) {
		return (void *)sw_hwtimer_set_real_time_mode;
	}
	addr = dlsym(RTLD_DEFAULT, name);
	if (addr == NULL) {
		nsi_print_error_and_exit("embedded SW: no runner symbol %s\n", name);
	}
	return addr;
}

/**
 * @brief Apply relocations.
 *
 * @param rela The relocations.
 * @param size Their octets.
 * @param sym  The dynamic symbol table.
 * @param str  Its string table.
 */
static void relocate(const elf64_rela_t *rela, uint64_t size, const elf64_sym_t *sym,
		     const char *str)
{
	for (size_t i = 0; i < size / sizeof(*rela); i++) {
		uint64_t *where = (uint64_t *)(sw_base + rela[i].r_offset);
		const elf64_sym_t *s = &sym[ELF64_R_SYM(rela[i].r_info)];

		switch (ELF64_R_TYPE(rela[i].r_info)) {
		case R_AARCH64_RELATIVE:
			*where = (uint64_t)sw_base + rela[i].r_addend;
			break;
		case R_AARCH64_ABS64:
		case R_AARCH64_GLOB_DAT:
		case R_AARCH64_JUMP_SLOT:
			*where = (s->st_shndx != 0 ? (uint64_t)sw_base + s->st_value
						   : (uint64_t)runner_symbol(str + s->st_name)) +
				 rela[i].r_addend;
			break;
		default:
			nsi_print_error_and_exit("embedded SW: relocation type %u not supported\n",
						 ELF64_R_TYPE(rela[i].r_info));
		}
	}
}

/**
 * @brief An embedded SW symbol, from its full symbol table: the hooks are hidden.
 *
 * shortcut: needs the symbol table, so the embedded SW must not be stripped; use the dynamic
 * table instead if it ever must be.
 *
 * @param name The symbol.
 *
 * @return Its address, or NULL if it has none.
 */
static void *sw_symbol(const char *name)
{
	const elf64_ehdr_t *eh = (const elf64_ehdr_t *)sw_file;
	const elf64_shdr_t *sh = (const elf64_shdr_t *)(sw_file + eh->e_shoff);

	for (int i = 0; i < eh->e_shnum; i++) {
		if (sh[i].sh_type != SHT_SYMTAB) {
			continue;
		}
		const elf64_sym_t *sym = (const elf64_sym_t *)(sw_file + sh[i].sh_offset);
		const char *str = (const char *)(sw_file + sh[sh[i].sh_link].sh_offset);

		for (size_t j = 0; j < sh[i].sh_size / sizeof(*sym); j++) {
			if (sym[j].st_shndx != 0 && strcmp(str + sym[j].st_name, name) == 0) {
				return sw_base + sym[j].st_value;
			}
		}
	}
	return NULL;
}

/** Map the embedded SW and bind it to the runner; runs before main(). */
__attribute__((constructor)) static void nsi_load_cpu0_sw(void)
{
	unsigned long file_size;
	const elf64_ehdr_t *eh;
	const elf64_phdr_t *ph;
	const elf64_dyn_t *dyn = NULL;
	const elf64_sym_t *sym = NULL;
	const char *str = NULL;
	uint64_t rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0, span = 0;
	size_t page = (size_t)sysconf(_SC_PAGESIZE);

	sw_file = getsectiondata(&_mh_execute_header, NSI_SW_SEGMENT, NSI_SW_SECTION, &file_size);
	if (sw_file == NULL) {
		return; /* no embedded SW: the weak hooks shut the CPU down */
	}
	eh = (const elf64_ehdr_t *)sw_file;
	if (memcmp(eh->e_ident, "\177ELF", 4) != 0 || eh->e_type != ET_DYN ||
	    eh->e_machine != EM_AARCH64) {
		nsi_print_error_and_exit("embedded SW: not an AArch64 ELF shared object\n");
	}
	ph = (const elf64_phdr_t *)(sw_file + eh->e_phoff);
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type == PT_TLS) {
			nsi_print_error_and_exit("embedded SW: TLS is not supported\n");
		}
		if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > span) {
			span = ph[i].p_vaddr + ph[i].p_memsz;
		}
	}
	span = (span + page - 1) & ~(page - 1);
	sw_base = mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (sw_base == MAP_FAILED) {
		nsi_print_error_and_exit("embedded SW: cannot map %llu octets\n", span);
	}
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type == PT_LOAD) {
			memcpy(sw_base + ph[i].p_vaddr, sw_file + ph[i].p_offset, ph[i].p_filesz);
		} else if (ph[i].p_type == PT_DYNAMIC) {
			dyn = (const elf64_dyn_t *)(sw_base + ph[i].p_vaddr);
		}
	}
	for (; dyn != NULL && dyn->d_tag != DT_NULL; dyn++) {
		switch (dyn->d_tag) {
		case DT_RELA:
			rela = dyn->d_val;
			break;
		case DT_RELASZ:
			relasz = dyn->d_val;
			break;
		case DT_JMPREL:
			jmprel = dyn->d_val;
			break;
		case DT_PLTRELSZ:
			pltrelsz = dyn->d_val;
			break;
		case DT_SYMTAB:
			sym = (const elf64_sym_t *)(sw_base + dyn->d_val);
			break;
		case DT_STRTAB:
			str = (const char *)(sw_base + dyn->d_val);
			break;
		case DT_INIT:
		case DT_INIT_ARRAY:
			nsi_print_error_and_exit("embedded SW: initialization functions not "
						 "supported\n");
		}
	}
	relocate((const elf64_rela_t *)(sw_base + rela), relasz, sym, str);
	relocate((const elf64_rela_t *)(sw_base + jmprel), pltrelsz, sym, str);
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & PF_X)) {
			uint64_t start = ph[i].p_vaddr & ~(page - 1);
			uint64_t end = (ph[i].p_vaddr + ph[i].p_memsz + page - 1) & ~(page - 1);

			sys_icache_invalidate(sw_base + start, end - start);
			if (mprotect(sw_base + start, end - start, PROT_READ | PROT_EXEC) != 0) {
				nsi_print_error_and_exit("embedded SW: cannot map code RX\n");
			}
		}
	}
	sw_pre_cmdline_hooks = (void (*)(void))sw_symbol("nsif_cpu0_pre_cmdline_hooks");
	sw_pre_hw_init_hooks = (void (*)(void))sw_symbol("nsif_cpu0_pre_hw_init_hooks");
	sw_boot = (void (*)(void))sw_symbol("nsif_cpu0_boot");
	sw_cleanup = (int (*)(void))sw_symbol("nsif_cpu0_cleanup");
	sw_irq_raised = (void (*)(void))sw_symbol("nsif_cpu0_irq_raised");
	sw_irq_raised_from_sw = (void (*)(void))sw_symbol("nsif_cpu0_irq_raised_from_sw");
	sw_test_hook = (int (*)(void *))sw_symbol("nsif_cpu0_test_hook");
}

/* The hooks the runner calls, into the embedded SW when it has them. */

void nsif_cpu0_pre_cmdline_hooks(void)
{
	if (sw_pre_cmdline_hooks != NULL) {
		sw_pre_cmdline_hooks();
	}
}

void nsif_cpu0_pre_hw_init_hooks(void)
{
	if (sw_pre_hw_init_hooks != NULL) {
		sw_pre_hw_init_hooks();
	}
}

void nsif_cpu0_boot(void)
{
	if (sw_boot != NULL) {
		sw_boot();
	} else {
		nsi_print_trace("%s: Attempted boot of CPU without image. "
				"CPU shut down permanently\n",
				__func__);
	}
}

int nsif_cpu0_cleanup(void)
{
	return sw_cleanup != NULL ? sw_cleanup() : 0;
}

void nsif_cpu0_irq_raised(void)
{
	if (sw_irq_raised != NULL) {
		sw_irq_raised();
	}
}

void nsif_cpu0_irq_raised_from_sw(void)
{
	if (sw_irq_raised_from_sw != NULL) {
		sw_irq_raised_from_sw();
	}
}

int nsif_cpu0_test_hook(void *p)
{
	return sw_test_hook != NULL ? sw_test_hook(p) : 0;
}

#endif /* __APPLE__ */

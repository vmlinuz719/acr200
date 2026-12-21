/*
 * mmu.h - Virtual to physical address translation.
 *
 * A virtual address has 24 bits. Numbering bits from the MSB:
 *   bits 0-7    index into the page directory
 *   bits 8-15   index into the page table
 *   bits 16-23  word within the 256-word page
 *
 * The page directory is one page (256 entries) whose physical page number is
 * in the PDP register. Each directory entry that is present points to
 * a page table, also one page of 256 entries.
 *
 * Page table entry, bits numbered from the MSB:
 *   bit 0       Present
 *   bit 1       Supervisor-only
 *   bit 2       Read-only (applies in supervisor mode too)
 *   bit 3       No-execute
 *   bits 4-15   Physical page number
 *
 * Page directory entries have the same layout but only Present and the
 * physical page number are used.
 *
 * Each CPU caches translations in a small TLB. The TLB is not kept coherent
 * with memory: software must flush it after changing page tables.
 */
#ifndef MMU_H
#define MMU_H

#include "cpu.h"

#define PTE_PRESENT            WORD_BIT(0)
#define PTE_SUPERVISOR_ONLY    WORD_BIT(1)
#define PTE_READ_ONLY          WORD_BIT(2)
#define PTE_NO_EXECUTE         WORD_BIT(3)
#define PTE_PHYSICAL_PAGE_MASK 0x0FFFu

/* Translate an address for the given kind of access, with the CPU's current
   privilege. Returns TRAP_NONE on success. */
trap_reason_t mmu_translate(cpu_t *cpu, virtual_address_t virtual_address,
                            access_type_t access, physical_address_t *physical_address);

void mmu_flush_tlb(cpu_t *cpu);
void mmu_flush_tlb_entry(cpu_t *cpu, virtual_address_t virtual_address);

#endif /* MMU_H */

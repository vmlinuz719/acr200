/*
 * mmu.c - Virtual to physical address translation.
 */
#include "mmu.h"

#include "memory.h"

static unsigned tlb_index_for(uint16_t virtual_page_number)
{
    return virtual_page_number % TLB_ENTRY_COUNT;
}

static bool tlb_lookup(cpu_t *cpu, uint16_t virtual_page_number, word_t *page_table_entry)
{
    tlb_entry_t *entry = &cpu->tlb[tlb_index_for(virtual_page_number)];
    if (entry->valid && entry->virtual_page_number == virtual_page_number) {
        *page_table_entry = entry->page_table_entry;
        return true;
    }
    return false;
}

static void tlb_insert(cpu_t *cpu, uint16_t virtual_page_number, word_t page_table_entry)
{
    tlb_entry_t *entry = &cpu->tlb[tlb_index_for(virtual_page_number)];
    entry->valid = true;
    entry->virtual_page_number = virtual_page_number;
    entry->page_table_entry = page_table_entry;
}

void mmu_flush_tlb(cpu_t *cpu)
{
    for (unsigned index = 0; index < TLB_ENTRY_COUNT; index++) {
        cpu->tlb[index].valid = false;
    }
}

void mmu_flush_tlb_entry(cpu_t *cpu, virtual_address_t virtual_address)
{
    uint16_t virtual_page_number = (uint16_t)((virtual_address & VIRTUAL_ADDRESS_MASK) >> PAGE_NUMBER_SHIFT);
    tlb_entry_t *entry = &cpu->tlb[tlb_index_for(virtual_page_number)];
    if (entry->virtual_page_number == virtual_page_number) {
        entry->valid = false;
    }
}

static physical_address_t make_physical_address(word_t physical_page, unsigned word_in_page)
{
    return ((physical_address_t)physical_page << PAGE_NUMBER_SHIFT) | word_in_page;
}

/* Read the page directory and page table to find the entry for a virtual page. */
static trap_reason_t walk_page_tables(cpu_t *cpu, uint16_t virtual_page_number, word_t *page_table_entry)
{
    unsigned directory_index = virtual_page_number >> 8;
    unsigned page_table_index = virtual_page_number & 0xFFu;

    physical_address_t directory_entry_address = make_physical_address(cpu->page_directory_register & PDR_PHYSICAL_PAGE_MASK, directory_index);
    tagged_word_t directory_entry;
    if (physical_read(directory_entry_address, &directory_entry) != MEMORY_OK) {
        return TRAP_BUS_ERROR;
    }
    if ((directory_entry.value & PTE_PRESENT) == 0) {
        return TRAP_DIRECTORY_NOT_PRESENT;
    }

    word_t page_table_page = directory_entry.value & PTE_PHYSICAL_PAGE_MASK;
    physical_address_t page_entry_address = make_physical_address(page_table_page, page_table_index);
    tagged_word_t page_entry;
    if (physical_read(page_entry_address, &page_entry) != MEMORY_OK) {
        return TRAP_BUS_ERROR;
    }
    if ((page_entry.value & PTE_PRESENT) == 0) {
        return TRAP_PAGE_NOT_PRESENT;
    }

    *page_table_entry = page_entry.value;
    return TRAP_NONE;
}

static trap_reason_t check_access_rights(word_t page_table_entry, access_type_t access, bool supervisor)
{
    if ((page_table_entry & PTE_SUPERVISOR_ONLY) != 0 && !supervisor) {
        return TRAP_SUPERVISOR_ONLY;
    }
    if (access == ACCESS_WRITE && (page_table_entry & PTE_READ_ONLY) != 0) {
        return TRAP_READ_ONLY;
    }
    if (access == ACCESS_EXECUTE && (page_table_entry & PTE_NO_EXECUTE) != 0) {
        return TRAP_NO_EXECUTE;
    }
    return TRAP_NONE;
}

trap_reason_t mmu_translate(cpu_t *cpu, virtual_address_t virtual_address,
                            access_type_t access, physical_address_t *physical_address)
{
    virtual_address &= VIRTUAL_ADDRESS_MASK;

    /* With virtual memory off (VME clear), virtual addresses are physical and
       must fit in 20 bits. This is checked first: it is the common case. */
    if (!cpu_psw_flag(cpu, PSW_VIRTUAL_MEMORY)) {
        if (virtual_address >= PHYSICAL_ADDRESS_SPACE_WORDS) {
            return TRAP_BUS_ERROR;
        }
        *physical_address = virtual_address;
        return TRAP_NONE;
    }

    bool supervisor = cpu_psw_flag(cpu, PSW_SUPERVISOR);

    uint16_t virtual_page_number = (uint16_t)(virtual_address >> PAGE_NUMBER_SHIFT);
    unsigned word_in_page = virtual_address & PAGE_OFFSET_MASK;

    word_t page_table_entry;
    if (!tlb_lookup(cpu, virtual_page_number, &page_table_entry)) {
        trap_reason_t walk_result = walk_page_tables(cpu, virtual_page_number, &page_table_entry);
        if (walk_result != TRAP_NONE) {
            return walk_result;
        }
        tlb_insert(cpu, virtual_page_number, page_table_entry);
    }

    trap_reason_t rights_result = check_access_rights(page_table_entry, access, supervisor);
    if (rights_result != TRAP_NONE) {
        return rights_result;
    }

    word_t physical_page = page_table_entry & PTE_PHYSICAL_PAGE_MASK;
    *physical_address = make_physical_address(physical_page, word_in_page);
    return TRAP_NONE;
}

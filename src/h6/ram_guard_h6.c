/*
 * StormAGA Allwinner H6 / Emu68 - safe, read-only FDT DRAM range validation.
 * Board adapter ONLY. No writes to H6 CCU/MMIO/NAND/SD.
 * Mainline TX6 DTB may not contain /memory; U-Boot must supply it at runtime.
 * This diagnostic is not an Amiga memory layout or complete reservation model.
 */
#include <stdint.h>
#include "devicetree.h"
#include "support.h"
#include "A64.h"

#define H6_RAM_BASE 0x40000000ULL
#define H6_RAM_END_EXCLUSIVE 0x100000000ULL
#define H6_RAM_MIN_BYTES (512ULL * 1024ULL * 1024ULL)
#define H6_RAM_MAX_BYTES (3ULL * 1024ULL * 1024ULL * 1024ULL)
#define H6_ALIGN 0x200000ULL

static void h6_print_range(uint64_t base, uint64_t end, uint64_t bytes)
{
    kprintf("[H6 DRAM] physical: 0x%08x%08x..0x%08x%08x (%d MiB)\n",
            (uint32_t)(base >> 32), (uint32_t)base,
            (uint32_t)(end >> 32), (uint32_t)end,
            (unsigned)(bytes >> 20));
}
int h6_validate_ram_map(void)
{
    of_node_t *mem = dt_find_node("/memory");
    if (!mem) {
        kprintf("[H6 DRAM] FAIL: /memory absent. U-Boot must install actual RAM range in FDT.\n");
        return 0;
    }
    of_property_t *reg=dt_find_property(mem,"reg");
    if (!reg || !reg->op_value || !reg->op_length) {
        kprintf("[H6 DRAM] FAIL: /memory/reg empty or absent.\n");
        return 0;
    }
    int ac=(int)dt_get_property_value_u32(mem,"#address-cells",0,1);
    int sc=(int)dt_get_property_value_u32(mem,"#size-cells",0,1);
    if ((ac!=1 && ac!=2) || (sc!=1 && sc!=2)) {
        kprintf("[H6 DRAM] FAIL: address-cells=%d size-cells=%d unsupported.\n",ac,sc);
        return 0;
    }
    unsigned stride=(unsigned)(ac+sc)*4u;
    if ((reg->op_length % stride)!=0 || reg->op_length / stride > 8u) {
        kprintf("[H6 DRAM] FAIL: malformed or too many memory entries (%d bytes).\n",
                reg->op_length);
        return 0;
    }
    const uint32_t *words=(const uint32_t *)reg->op_value;
    uint64_t total=0;
    uint64_t last_end=0;
    unsigned blocks=reg->op_length / stride;
    if (blocks==0) return 0;
    for(unsigned i=0;i<blocks;i++) {
        uint64_t base=0,bytes=0;
        for(int c=0;c<ac;c++) base=(base<<32)|BE32(*words++);
        for(int c=0;c<sc;c++) bytes=(bytes<<32)|BE32(*words++);
        uint64_t end=base+bytes;
        h6_print_range(base,end,bytes);
        if (bytes==0 || end<=base || base<H6_RAM_BASE ||
            end>H6_RAM_END_EXCLUSIVE ||
            (base&(H6_ALIGN-1u)) || (bytes&(H6_ALIGN-1u))) {
            kprintf("[H6 DRAM] FAIL: out of H6 addressable DRAM, unaligned or overflow.\n");
            return 0;
        }
        if (i && base<last_end) {
            kprintf("[H6 DRAM] FAIL: overlapping or unsorted DRAM blocks.\n");
            return 0;
        }
        last_end=end;
        total+=bytes;
        if (total>H6_RAM_MAX_BYTES) {
            kprintf("[H6 DRAM] FAIL: >3 GiB usable memory claimed.\n");
            return 0;
        }
    }
    if (total<H6_RAM_MIN_BYTES) {
        kprintf("[H6 DRAM] FAIL: less than 512 MiB memory.\n");
        return 0;
    }
    kprintf("[H6 DRAM] VALIDATED: %d blocks / %d MiB within H6 32-bit window.\n",
            blocks,(unsigned)(total>>20));
    kprintf("[H6 DRAM] NOTE: FDT reservation holes and chipset allocations not yet audited.\n");
    return 1;
}

/* Caller first validates /memory with h6_validate_ram_map().
 * Reject U-Boot initrd that crosses RAM/IO holes or exceeds a real DRAM bank.
 * FDT reserved-memory carveouts remain a separate later check. */
int h6_ram_span_contains(uint64_t start,uint64_t end)
{
    if(end<=start || start<0x40000000ULL || end>0x100000000ULL) return 0;
    of_node_t *mem=dt_find_node("/memory");
    if(!mem)return 0;
    of_property_t *p=dt_find_property(mem,"reg");
    if(!p || !p->op_value || !p->op_length)return 0;
    int ac=(int)dt_get_property_value_u32(mem,"#address-cells",0,1);
    int sc=(int)dt_get_property_value_u32(mem,"#size-cells",0,1);
    if((ac!=1&&ac!=2)||(sc!=1&&sc!=2))return 0;
    const uint32_t stride=(uint32_t)(ac+sc)*4u;
    if(p->op_length%stride || p->op_length/stride>8u)return 0;
    const uint32_t *w=(const uint32_t *)p->op_value;
    for(unsigned i=0;i<p->op_length/stride;i++){
        uint64_t base=0,sz=0;
        for(int c=0;c<ac;c++)base=(base<<32)|BE32(*w++);
        for(int c=0;c<sc;c++)sz=(sz<<32)|BE32(*w++);
        if(sz && base+sz>base && start>=base && end<=base+sz)
            return 1;
    }
    return 0;
}

/* Emulator only (-DH6_TEST_VIRTIO): virtio-mmio v2 block device in place of the SD slot. */
static uint8_t *vq; static uint64_t vqp; static uintptr_t vb; static uint16_t vidx;
static uint32_t vr(unsigned r){ return rd32le(vb+r); } static void vw(unsigned r,uint32_t v){ wr32le(vb+r,v); __asm__ volatile("dsb sy"); }
static void p16(uint8_t *p,uint16_t v){ p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8); } static void p32(uint8_t *p,uint32_t v){ p16(p,(uint16_t)v);p16(p+2,(uint16_t)(v>>16)); } static void p64(uint8_t *p,uint64_t v){ p32(p,(uint32_t)v);p32(p+4,(uint32_t)(v>>32)); }
static int card_init(void)
{
    mmu_map(0x0a000000UL,0x0a000000UL,0x4000UL,MMU_ACCESS|MMU_NS|MMU_ATTR_DEVICE,0);
    for(unsigned i=0;i<32;i++){ vb=0x0a000000UL+0x200u*i; if(vr(0)==0x74726976u&&vr(8)==2u)break; vb=0; }
    if(!vb)return -1;
    vq=(uint8_t*)tlsf_malloc_aligned(tlsf,8192,4096); memset(vq,0,8192); vqp=mmu_virt2phys((uintptr_t)vq);
    vw(0x70,0);vw(0x70,1);vw(0x70,3);vw(0x24,0);vw(0x20,0);vw(0x24,1);vw(0x20,1);vw(0x70,11);
    vw(0x30,0);vw(0x38,8);vw(0x80,(uint32_t)vqp);vw(0x84,(uint32_t)(vqp>>32));vw(0x90,(uint32_t)(vqp+0x400));vw(0x94,(uint32_t)(vqp>>32));vw(0xa0,(uint32_t)(vqp+0x800));vw(0xa4,(uint32_t)(vqp>>32));vw(0x44,1);vw(0x70,15);
    return 0;
}
static int card_read(uint32_t lba,unsigned n,void *dst)
{
    static uint8_t bounce[65536] __attribute__((aligned(4096))); uint8_t *h=vq+0xc00;
    p32(h,0);p32(h+4,0);p64(h+8,lba); h[16]=0xff;
    p64(vq,vqp+0xc00);p32(vq+8,16);p16(vq+12,1);p16(vq+14,1);
    p64(vq+16,mmu_virt2phys((uintptr_t)bounce));p32(vq+24,n*512u);p16(vq+28,3);p16(vq+30,2);
    p64(vq+32,vqp+0xc10);p32(vq+40,1);p16(vq+44,2);
    p16(vq+0x404+2*(vidx&7),0); __asm__ volatile("dmb sy"); vidx++; p16(vq+0x402,vidx); __asm__ volatile("dsb sy"); vw(0x50,0);
    while((uint16_t)(((volatile uint8_t*)vq)[0x802]|((volatile uint8_t*)vq)[0x803]<<8)!=vidx)__asm__ volatile("yield");
    __asm__ volatile("dmb sy"); if(((volatile uint8_t*)h)[16])return -1; memcpy(dst,bounce,n*512u); return 0;
}

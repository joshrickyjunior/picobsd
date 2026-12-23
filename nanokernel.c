/* nanokernel.c - x86_64 FreeBSD-ABI nanokernel with VFS and /dev */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;
typedef long i64;
typedef unsigned long usize;

#define BOOT_MAGIC 0x4B4E414E
typedef struct { char name[32]; u64 addr; u64 size; } boot_module_t;
static char cwd[256] = "/";
typedef struct {
    u32 magic; u32 version;
    u64 fb_addr; u32 fb_width, fb_height, fb_pitch; u32 fb_bpp;
    u32 fb_format; u32 fb_reserved;
    u64 fb_size;
    u32 fb_masks[4];
    u64 mmap_addr; u64 mmap_size; u64 mmap_desc_size; u32 mmap_desc_ver;
    u32 module_count; u64 modules_addr;
    u64 acpi_rsdp; u64 kernel_base; u64 kernel_size;
} boot_info_t;

/* ---------------- serial ---------------- */
#define COM1 0x3f8
static inline void outb(u16 p,u8 v){ __asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p)); }
static inline u8 inb(u16 p){ u8 v; __asm__ volatile("inb %1,%0":"=a"(v):"Nd"(p)); return v; }
static void serial_init(void){
    outb(COM1+1,0); outb(COM1+3,0x80); outb(COM1+0,1); outb(COM1+1,0); outb(COM1+3,0x03); outb(COM1+2,0xC7); outb(COM1+4,0x0B);
}
static void serial_putc(char c){ while(!(inb(COM1+5)&0x20)){} outb(COM1,c); }

/* ---------------- kprintf ---------------- */
static void (*console_putc_fn)(char)=serial_putc;
static void kputc(char c){ console_putc_fn(c); if(c=='\n') serial_putc('\r'); }
static void kputs(const char *s){ while(*s) kputc(*s++); }
static void kvprintf(const char *fmt, va_list ap){
    char buf[64];
    for(const char *p=fmt;*p;p++){
        if(*p!='%'){ kputc(*p); continue; }
        p++;
        if(*p=='s'){ const char *s=va_arg(ap,const char*); if(!s)s="(null)"; kputs(s); }
        else if(*p=='c'){ char c=(char)va_arg(ap,int); kputc(c); }
        else if(*p=='d'||*p=='i'){ i64 v=va_arg(ap,i64); if(v<0){kputc('-');v=-v;} int n=0; if(v==0)buf[n++]='0'; while(v){buf[n++]= '0'+(v%10); v/=10;} while(n)kputc(buf[--n]); }
        else if(*p=='u'){ u64 v=va_arg(ap,u64); int n=0; if(v==0)buf[n++]='0'; while(v){buf[n++]='0'+(v%10); v/=10;} while(n)kputc(buf[--n]); }
        else if(*p=='x'||*p=='X'){ u64 v=va_arg(ap,u64); const char *hex="0123456789abcdef"; int n=0; if(v==0)buf[n++]='0'; while(v){buf[n++]=hex[v&15]; v>>=4;} while(n)kputc(buf[--n]); }
        else if(*p=='p'){ u64 v=(u64)va_arg(ap,void*); kputs("0x"); const char *hex="0123456789abcdef"; for(int i=60;i>=0;i-=4) kputc(hex[(v>>i)&15]); }
        else if(*p=='l'){ p++; if(*p=='x'||*p=='X'||*p=='u'||*p=='d'){ if(*p=='x'||*p=='X'){ u64 v=va_arg(ap,u64); const char *hex="0123456789abcdef"; for(int i=60;i>=0;i-=4) kputc(hex[(v>>i)&15]); } else { u64 v=va_arg(ap,u64); int n=0; if(v==0)buf[n++]='0'; while(v){buf[n++]='0'+(v%10); v/=10;} while(n)kputc(buf[--n]); } } else kputc('%'); }
        else if(*p=='%'){ kputc('%'); }
        else { kputc('%'); kputc(*p); }
    }
}
static void kprintf(const char *fmt, ...){ va_list ap; va_start(ap,fmt); kvprintf(fmt,ap); va_end(ap); }

/* ---------------- memory helpers ---------------- */
static void *memset(void *d,int c,size_t n){ u8 *p=d; for(size_t i=0;i<n;i++)p[i]=c; return d; }
static void *memcpy(void *d,const void *s,size_t n){ u8 *a=d; const u8 *b=s; for(size_t i=0;i<n;i++)a[i]=b[i]; return d; }

static size_t strlen(const char *s){ size_t n=0; while(s[n])n++; return n; }
static int strcmp(const char *a,const char *b){ while(*a&&*a==*b){a++;b++;} return (unsigned char)*a-(unsigned char)*b; }
static char *strcpy(char *d,const char *s){ char *r=d; while((*d++=*s++)); return r; }
static char *strcat(char *d,const char *s);

/* ---------------- page allocator ---------------- */
typedef struct { u64 base; u64 pages; } memregion_t;
static memregion_t mem_regions[128];
static int mem_region_count=0;
static u8 page_bitmap[32768];
#define PM_MAX_PAGES ((u64)sizeof(page_bitmap) * 8ULL)
static int page_is_used(u64 p){
    u64 page = p >> 12;
    if(page >= PM_MAX_PAGES) return 1;
    return (page_bitmap[page >> 3] >> (page & 7)) & 1;
}
static void page_set_used(u64 p){
    u64 page = p >> 12;
    if(page < PM_MAX_PAGES) page_bitmap[page >> 3] |= (u8)(1U << (page & 7));
}
static void pm_reserve_range(u64 base, u64 size){
    if(!size || base + size < base) return;
    u64 first = base >> 12;
    u64 last = (base + size + 4095ULL) >> 12;
    if(last > PM_MAX_PAGES) last = PM_MAX_PAGES;
    for(u64 page=first; page<last; ++page)
        page_bitmap[page >> 3] |= (u8)(1U << (page & 7));
}
static int mr_idx=0;
static u64 mr_next=0;

static void mm_init(boot_info_t *bi){
    u64 desc_size = bi->mmap_desc_size; if(desc_size<48) desc_size=48;
    u8 *p = (u8*)(usize)bi->mmap_addr;
    u64 end = bi->mmap_addr + bi->mmap_size;
    for(; p + desc_size <= (u8*)(usize)end; p += desc_size){
        u32 type = *(u32*)p;
        u64 phys = *(u64*)(p+8);
        u64 pages = *(u64*)(p+32);
        if(type != 7) continue;
        if(phys < 0x100000) { if(phys + pages*4096 <= 0x100000) continue; u64 skip = (0x100000 - phys + 4095)/4096; if(skip>=pages) continue; phys += skip*4096; pages -= skip; }
        if(phys >= (1ULL<<30)) continue;
        if(phys + pages*4096 > (1ULL<<30)) pages = ((1ULL<<30)-phys)/4096;
        if(pages==0) continue;
        if(mem_region_count < 128){ mem_regions[mem_region_count].base=phys; mem_regions[mem_region_count].pages=pages; mem_region_count++; }
    }
}
static u64 pm_alloc_page(void){
    for(;;){
        if(mr_idx >= mem_region_count) return 0;
        if(mr_next == 0) mr_next = mem_regions[mr_idx].base;
        u64 region_end = mem_regions[mr_idx].base + mem_regions[mr_idx].pages*4096;
        if(mr_next >= region_end){ mr_idx++; mr_next=0; continue; }
        if(mr_next >= 0x2000000 && mr_next < 0x2800000){ mr_next = 0x2800000; continue; }
        u64 p = mr_next;
        if(page_is_used(p)){ mr_next += 4096; continue; }
        mr_next += 4096;
        page_set_used(p);
        u8 *q = (u8*)(usize)p;
        for(int i=0;i<4096;i++) q[i]=0;
        return p;
    }
}

/* ---------------- paging ---------------- */
static u64 pml4[512] __attribute__((aligned(4096)));
static u64 pdpt[512] __attribute__((aligned(4096)));
static u64 kpd[512]  __attribute__((aligned(4096)));
static u64 user_pd[512] __attribute__((aligned(4096)));

static void paging_init(void){
    for(int i=0;i<512;i++){ pml4[i]=0; pdpt[i]=0; kpd[i]=0; user_pd[i]=0; }
    pml4[0] = (u64)(usize)pdpt | 7;
    pdpt[0] = (u64)(usize)kpd | 3;
    for(int i=0;i<512;i++) kpd[i] = ((u64)i*0x200000) | 0x83;
    pdpt[1] = (u64)(usize)user_pd | 7;
    __asm__ volatile("mov %0, %%cr3" :: "r"(pml4) : "memory");
}
static inline void invlpg(u64 addr){ __asm__ volatile("invlpg (%0)" :: "r"(addr) : "memory"); }
static int vmm_map_user(u64 va, u64 pa, u64 flags){
    if((va & 0xFFF)!=0 || (pa & 0xFFF)!=0) return -1;
    if(va < 0x40000000ULL || va >= 0x80000000ULL) return -1;
    int pdi = (va >> 21) & 0x1FF;
    if(!(user_pd[pdi]&1)){
        u64 pg = pm_alloc_page(); if(!pg) return -1;
        user_pd[pdi] = pg | 7;
        u8 *q=(u8*)(usize)pg; for(int i=0;i<4096;i++) q[i]=0;
    }
    u64 *pt = (u64*)(usize)(user_pd[pdi] & ~0xFFF);
    int pti = (va >> 12) & 0x1FF;
    pt[pti] = pa | flags;
    invlpg(va);
    return 0;
}
static u64 vmm_user_pa(u64 va){
    /* This prototype currently exposes one user window: [1 GiB, 2 GiB). */
    if(va < 0x40000000ULL || va >= 0x80000000ULL) return 0;
    int pdi=(va>>21)&0x1FF;
    if(!(user_pd[pdi]&1)) return 0;
    u64 *pt=(u64*)(usize)(user_pd[pdi]&~0xFFF);
    int pti=(va>>12)&0x1FF;
    if(!(pt[pti]&1)) return 0;
    return (pt[pti]&~0xFFF) + (va&0xFFF);
}
static int vmm_user_mapped(u64 va, u64 len){
    if(len==0) return 1;
    u64 end=va+len; if(end<va) return 0;
    for(u64 a=va & ~0xFFF; a < end; a += 0x1000){
        if(vmm_user_pa(a)==0) return 0;
    }
    return 1;
}
static void vmm_clear_user(void){
    for(int i=0;i<512;i++){
        if(user_pd[i]&1){
            u64 *pt=(u64*)(usize)(user_pd[i]&~0xFFF);
            for(int j=0;j<512;j++) pt[j]=0;
        }
        user_pd[i]=0;
    }
}
static int copy_to_user(u64 uva, const void *src, u64 n){
    const u8 *s=src;
    for(u64 i=0;i<n;i++){
        u64 pa=vmm_user_pa(uva+i); if(!pa) return -1;
        ((u8*)(usize)pa)[0]=s[i];
    }
    return 0;
}
static int copy_from_user(void *dst, u64 uva, u64 n){
    u8 *d=dst;
    for(u64 i=0;i<n;i++){
        u64 pa=vmm_user_pa(uva+i); if(!pa) return -1;
        d[i]=((const u8*)(usize)pa)[0];
    }
    return 0;
}

/* ---------------- GOP framebuffer resource ---------------- */
#define FB_CACHE_UC_FLAGS 0x18ULL /* PWT|PCD => UC with the architectural default PAT */
#define XM_FB_IOCTL_GETINFO 0x584D0001ULL

typedef struct {
    u32 width, height, pitch, bpp;
    u32 format, reserved;
    u32 masks[4];
    u64 size;
} fb_info_t;

static u64 fb_phys = 0;
static u64 fb_bytes = 0;
static u64 fb_map_bytes = 0;
static u32 fb_width = 0, fb_height = 0, fb_pitch = 0, fb_format = 0;
static u32 fb_masks[4];
static int fb_ready = 0;

static int fb_validate_masks(const boot_info_t *bi){
    if(bi->fb_format == 0 || bi->fb_format == 1) return 1;
    if(bi->fb_format != 2) return 0;
    u32 r=bi->fb_masks[0], g=bi->fb_masks[1], b=bi->fb_masks[2], a=bi->fb_masks[3];
    if(!r || !g || !b) return 0;
    if((r&g) || (r&b) || (g&b) || (a&(r|g|b))) return 0;
    return 1;
}

static void fb_init(const boot_info_t *bi){
    if(!bi || bi->magic != BOOT_MAGIC || bi->version < 3 || !bi->fb_addr ||
       !bi->fb_size || !bi->fb_width || !bi->fb_height || bi->fb_bpp != 32 ||
       bi->fb_width > 16384 || bi->fb_height > 16384 ||
       bi->fb_width > 0xFFFFFFFFU/4U || bi->fb_pitch < bi->fb_width*4U ||
       !fb_validate_masks(bi)) {
        kprintf("GOP: framebuffer handoff rejected\n");
        return;
    }
    u64 need=(u64)bi->fb_pitch*(u64)bi->fb_height;
    if(need/(u64)bi->fb_height != bi->fb_pitch || need > bi->fb_size ||
       bi->fb_addr + need < bi->fb_addr || bi->fb_addr >= (1ULL<<52) ||
       bi->fb_addr + need > (1ULL<<52)) {
        kprintf("GOP: invalid framebuffer extent\n");
        return;
    }
    /* GOP framebuffer bases are page aligned by firmware; enforce this so mmap()
       returns a normal page-aligned pointer to pixel (0,0). */
    if(bi->fb_addr & 0xFFFULL){
        kprintf("GOP: unaligned physical framebuffer base; disabled\n");
        return;
    }
    fb_phys=bi->fb_addr;
    fb_bytes=need;
    fb_map_bytes=(need+4095ULL)&~4095ULL;
    fb_width=bi->fb_width; fb_height=bi->fb_height;
    fb_pitch=bi->fb_pitch; fb_format=bi->fb_format;
    for(int i=0;i<4;i++) fb_masks[i]=bi->fb_masks[i];

    /* Never let the RAM allocator hand framebuffer pages out as ordinary RAM. */
    pm_reserve_range(fb_phys,fb_map_bytes);

    /* The low 1-GiB identity map uses 2-MiB PDEs. Switch any aliasing large
       pages to UC as well, avoiding a WB/UC cache-type alias for the GOP BAR. */
    u64 first=fb_phys>>21;
    u64 last=(fb_phys+fb_map_bytes-1)>>21;
    for(u64 idx=first; idx<=last && idx<512; ++idx)
        kpd[idx] |= FB_CACHE_UC_FLAGS;

    fb_ready=1;
    kprintf("GOP: /dev/fb0 ready phys=%p %ux%u pitch=%u bytes=%lu fmt=%u\n",
            (void*)(usize)fb_phys, fb_width, fb_height, fb_pitch, fb_bytes, fb_format);
}

static int fb_get_info(u64 user_ptr){
    if(!fb_ready) return -19;
    fb_info_t info;
    info.width=fb_width; info.height=fb_height; info.pitch=fb_pitch; info.bpp=32;
    info.format=fb_format; info.reserved=0;
    for(int i=0;i<4;i++) info.masks[i]=fb_masks[i];
    info.size=fb_bytes;
    return copy_to_user(user_ptr,&info,sizeof(info)) ? -14 : 0;
}

/* ---------------- GDT / TSS / IDT ---------------- */
struct tss64 { u32 r0; u64 rsp0; u64 rsp1; u64 rsp2; u64 ist[7]; u64 r1; u64 rsv; u16 r2; u16 iomap; } __attribute__((packed));
static struct tss64 tss;
u8 syscall_stack[32768] __attribute__((aligned(16), used));
static u8 irq_stack[16384] __attribute__((aligned(16)));

static u64 gdt[10];
static struct { u16 limit; u64 base; } __attribute__((packed)) gdtr;
static struct { u16 limit; u64 base; } __attribute__((packed)) idtr;
static u64 idt[256*2];

static void gdt_init(void){
    gdt[0]=0;
    gdt[2]=0x00AF9A000000FFFFULL | (1ULL<<53);
    gdt[3]=0x00AF92000000FFFFULL;
    gdt[4]=0x00AFFA000000FFFFULL;
    gdt[5]=0x00AFF2000000FFFFULL;
    gdt[6]=0x00AFFA000000FFFFULL | (1ULL<<53);
    gdt[7] = ((u64)(usize)&tss & 0xFFFFFF) << 16;
    gdt[7] |= (sizeof(tss)-1);
    gdt[7] |= 0x89ULL << 40;
    gdt[7] |= (( (u64)(usize)&tss >> 24) & 0xFF) << 56;
    gdt[8] = (u64)(usize)&tss >> 32;
    memset(&tss,0,sizeof(tss));
    tss.rsp0 = (u64)(usize)&irq_stack[sizeof(irq_stack)];
    tss.iomap = sizeof(tss);
    gdtr.limit = sizeof(gdt)-1;
    gdtr.base = (u64)(usize)gdt;
    __asm__ volatile(
        "lgdt (%0)\n"
        "mov $0x18, %%ax\n"
        "mov %%ax, %%ds\n mov %%ax, %%es\n mov %%ax, %%ss\n"
        "pushq $0x10\n lea 1f(%%rip), %%rax\n pushq %%rax\n lretq\n"
        "1:\n"
        :: "r"(&gdtr) : "rax","memory");
    __asm__ volatile("ltr %%ax" :: "a"(0x38));
}

static void idt_set(int vec, void *handler){
    u64 addr = (u64)(usize)handler;
    idt[vec*2] = (addr & 0xFFFF) | ((u64)0x10 << 16) | (0x8EULL << 40) | ((addr & 0xFFFF0000ULL)<<32);
    idt[vec*2+1] = (addr >> 32);
}

extern void isr0(void),isr1(void),isr2(void),isr3(void),isr4(void),isr5(void),isr6(void),isr7(void);
extern void isr8(void),isr9(void),isr10(void),isr11(void),isr12(void),isr13(void),isr14(void),isr15(void);
extern void isr16(void),isr17(void),isr18(void),isr19(void),isr20(void),isr21(void),isr22(void),isr23(void);
extern void isr24(void),isr25(void),isr26(void),isr27(void),isr28(void),isr29(void),isr30(void),isr31(void);
extern void isr32(void);

static void *isr_table[33] = {
 &isr0,&isr1,&isr2,&isr3,&isr4,&isr5,&isr6,&isr7,
 &isr8,&isr9,&isr10,&isr11,&isr12,&isr13,&isr14,&isr15,
 &isr16,&isr17,&isr18,&isr19,&isr20,&isr21,&isr22,&isr23,
 &isr24,&isr25,&isr26,&isr27,&isr28,&isr29,&isr30,&isr31,
 &isr32
};

/* ISR stubs */
#define ISR_NOERR(n) __asm__(".global isr"#n"\n isr"#n":\n pushq $0\n pushq $"#n"\n jmp isr_common\n");
#define ISR_ERR(n) __asm__(".global isr"#n"\n isr"#n":\n pushq $"#n"\n jmp isr_common\n");
ISR_NOERR(0) ISR_NOERR(1) ISR_NOERR(2) ISR_NOERR(3) ISR_NOERR(4) ISR_NOERR(5) ISR_NOERR(6) ISR_NOERR(7)
ISR_ERR(8) ISR_NOERR(9) ISR_ERR(10) ISR_ERR(11) ISR_ERR(12) ISR_ERR(13) ISR_ERR(14) ISR_NOERR(15)
ISR_NOERR(16) ISR_ERR(17) ISR_NOERR(18) ISR_NOERR(19) ISR_NOERR(20) ISR_NOERR(21) ISR_NOERR(22) ISR_NOERR(23)
ISR_NOERR(24) ISR_NOERR(25) ISR_NOERR(26) ISR_NOERR(27) ISR_NOERR(28) ISR_NOERR(29) ISR_NOERR(30) ISR_NOERR(31)
ISR_NOERR(32)
__asm__(
"isr_common:\n"
" push %rax\n push %rbx\n push %rcx\n push %rdx\n push %rsi\n push %rdi\n push %rbp\n"
" push %r8\n push %r9\n push %r10\n push %r11\n push %r12\n push %r13\n push %r14\n push %r15\n"
" mov %rsp, %rdi\n call interrupt_dispatch\n"
" pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %r11\n pop %r10\n pop %r9\n pop %r8\n"
" pop %rbp\n pop %rdi\n pop %rsi\n pop %rdx\n pop %rcx\n pop %rbx\n pop %rax\n"
" add $16, %rsp\n iretq\n"
);

static volatile u64 ticks=0;
void interrupt_dispatch(u64 *frame){
    u64 vec = frame[15];
    if(vec==32){
        ticks++;
        outb(0x20,0x20);
        return;
    }
    kprintf("\nEXCEPTION %lu err=%lu\n", (u64)vec, (u64)frame[17]);
    for(;;) __asm__ volatile("hlt");
}

static void pic_init(void){
    outb(0x20,0x11); outb(0x21,0x20); outb(0x21,4); outb(0x21,1);
    outb(0xA0,0x11); outb(0xA1,0x28); outb(0xA1,2); outb(0xA1,1);
    outb(0x21,0xFE); outb(0xA1,0xFF);
}
static void timer_init(void){
    u16 div = 11932;
    outb(0x43,0x36);
    outb(0x40, div & 0xFF);
    outb(0x40, (div>>8)&0xFF);
}
static void idt_init(void){
    for(int i=0;i<33;i++) idt_set(i, isr_table[i]);
    for(int i=33;i<256;i++) idt_set(i, isr_table[0]); /* reuse; not ideal but ok */
    idtr.limit = sizeof(idt)-1;
    idtr.base = (u64)(usize)idt;
    __asm__ volatile("lidt (%0)" :: "r"(&idtr));
}

static void wrmsr(u32 msr,u64 val){ __asm__ volatile("wrmsr" :: "c"(msr), "a"((u32)(val)), "d"((u32)(val>>32))); }
static u64 rdmsr(u32 msr){ u32 a,d; __asm__ volatile("rdmsr":"=a"(a),"=d"(d):"c"(msr)); return ((u64)d<<32)|a; }

/* ---------------- VFS ---------------- */
typedef enum { VN_DIR, VN_FILE, VN_DEV } vtype_t;
typedef enum { DEV_NONE, DEV_NULL, DEV_ZERO, DEV_CONSOLE, DEV_FB0, DEV_RANDOM } dev_t;
typedef struct VfsNode {
    char name[64];
    vtype_t type;
    dev_t dev;
    struct VfsNode *parent;
    struct VfsNode *child;
    struct VfsNode *next;
    u8 *data;
    u64 size;
    u64 cap;
    int writable;
    u32 mode;
} VfsNode;

static VfsNode node_pool[256];
static int node_pool_used=0;
static VfsNode *alloc_node(void){
    if(node_pool_used >= 256) return NULL;
    VfsNode *n = &node_pool[node_pool_used++];
    memset(n,0,sizeof(*n));
    return n;
}
static VfsNode *root_dir;
static VfsNode *dev_dir;
static VfsNode *bin_dir;
static VfsNode *tmp_dir;
static VfsNode *console_node;

static VfsNode *vfs_child_find(VfsNode *dir, const char *name){
    for(VfsNode *c=dir->child;c;c=c->next) if(strcmp(c->name,name)==0) return c;
    return NULL;
}
static VfsNode *vfs_mkdir(VfsNode *parent, const char *name){
    VfsNode *n=alloc_node(); if(!n) return NULL;
    strcpy(n->name,name); n->type=VN_DIR; n->parent=parent; n->mode=0755;
    n->next=parent->child; parent->child=n; return n;
}
static VfsNode *vfs_mkfile(VfsNode *parent, const char *name, u8 *data, u64 size, int writable){
    VfsNode *n=alloc_node(); if(!n) return NULL;
    strcpy(n->name,name); n->type=VN_FILE; n->parent=parent; n->data=data; n->size=size; n->cap=size; n->writable=writable; n->mode=0644;
    n->next=parent->child; parent->child=n; return n;
}
static VfsNode *vfs_mkdev(VfsNode *parent, const char *name, dev_t d){
    VfsNode *n=alloc_node(); if(!n) return NULL;
    strcpy(n->name,name); n->type=VN_DEV; n->dev=d; n->parent=parent; n->mode=0666;
    n->next=parent->child; parent->child=n; return n;
}

static void path_canon(const char *in, char *out, const char *cwd){
    char full[1024]; full[0]=0;
    if(in[0]!='/'){ strcpy(full,cwd); if(strcmp(cwd,"/")!=0){ size_t l=strlen(full); full[l]='/'; full[l+1]=0; } }
    strcat(full,in);
    char parts[128][64]; int np=0;
    char buf[1024]; strcpy(buf,full);
    char *q=buf;
    while(*q && np<128){
        while(*q=='/') q++;
        if(!*q) break;
        char *s=q;
        while(*q && *q!='/') q++;
        if(*q){ *q=0; q++; }
        if(strlen(s)<64) strcpy(parts[np++],s);
    }
    char res[1024]; res[0]=0; int ri=0;
    res[ri++]='/'; res[ri]=0;
    for(int i=0;i<np;i++){
        if(strcmp(parts[i],".")==0) continue;
        if(strcmp(parts[i],"..")==0){
            if(ri>1){ ri--; while(ri>1 && res[ri-1]!='/') ri--; res[ri]=0; }
            continue;
        }
        if(ri>1) res[ri++]='/';
        for(char *c=parts[i];*c;c++) res[ri++]=*c;
        res[ri]=0;
    }
    if(ri==0){ res[0]='/'; res[1]=0; }
    strcpy(out,res);
}

static VfsNode *vfs_lookup(const char *path){
    char canon[512]; path_canon(path,canon,cwd);
    VfsNode *node=root_dir;
    if(strcmp(canon,"/")==0) return root_dir;
    char buf[512]; strcpy(buf,canon+1);
    char *q=buf;
    while(*q && node){
        while(*q=='/') q++;
        if(!*q) break;
        char *start=q;
        while(*q && *q!='/') q++;
        char saved=0; if(*q){ saved=*q; *q=0; }
        VfsNode *child=vfs_child_find(node,start);
        node=child;
        if(saved){ *q=saved; q++; }
    }
    return node;
}

static void vfs_init(boot_info_t *bi){
    root_dir=alloc_node(); strcpy(root_dir->name,"/"); root_dir->type=VN_DIR; root_dir->mode=0755;
    dev_dir=vfs_mkdir(root_dir,"dev");
    bin_dir=vfs_mkdir(root_dir,"bin");
    tmp_dir=vfs_mkdir(root_dir,"tmp");
    vfs_mkdir(root_dir,"etc");
    vfs_mkdir(root_dir,"proc");
    vfs_mkdev(dev_dir,"null",DEV_NULL);
    vfs_mkdev(dev_dir,"zero",DEV_ZERO);
    console_node=vfs_mkdev(dev_dir,"console",DEV_CONSOLE);
    vfs_mkdev(dev_dir,"tty",DEV_CONSOLE);
    vfs_mkdev(dev_dir,"random",DEV_RANDOM);
    vfs_mkdev(dev_dir,"fb0",DEV_FB0);
    /* etc/motd */
    VfsNode *etc=vfs_child_find(root_dir,"etc");
    const char *motd="Xmicro nanokernel (FreeBSD ELF64 ABI)\n";
    /* allocate mutable copy */
    u64 l=strlen(motd)+1;
    /* For now store pointer to literal (read-only) */
    vfs_mkfile(etc,"motd",(u8*)motd,l,0);
    /* modules */
    boot_module_t *mods=(boot_module_t*)(usize)bi->modules_addr;
    for(u32 i=0;i<bi->module_count && i<8;i++){
        if(mods[i].size==0) continue;
        /* name as given */
        vfs_mkfile(bin_dir, mods[i].name, (u8*)(usize)mods[i].addr, mods[i].size, 0);
    }
}

/* ---------------- process / fds ---------------- */
#define MAX_FDS 32
typedef struct { int used; VfsNode *node; u64 off; int flags; } Fd;
static Fd fds[MAX_FDS];
static u64 brk_base=0x60000000ULL;
static u64 brk_cur=0x60000000ULL;
static u64 mmap_next=0x50000000ULL;
static int proc_exited=0;
static int exit_code=0;

static int fd_alloc(void){ for(int i=0;i<MAX_FDS;i++) if(!fds[i].used) return i; return -1; }

/* kheap */
static u8 kheap[1024*1024] __attribute__((aligned(16)));
static usize kheap_off=0;
static void *kmalloc(usize n){
    n=(n+15)&~15;
    if(kheap_off+n>sizeof(kheap)) return NULL;
    void *r=&kheap[kheap_off]; kheap_off+=n; memset(r,0,n); return r;
}

/* ---------------- syscalls ---------------- */
static int sys_write(int fd, u64 bufptr, u64 count){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -9;
    if(count==0) return 0;
    if(!vmm_user_mapped(bufptr,count)) return -14;
    VfsNode *n=fds[fd].node;
    if(n->type==VN_DEV){
        u8 tmp[256];
        u64 done=0;
        while(done<count){
            u64 chunk=count-done; if(chunk>sizeof(tmp)) chunk=sizeof(tmp);
            if(copy_from_user(tmp,bufptr+done,chunk)!=0) return -14;
            if(n->dev==DEV_CONSOLE){
                for(u64 i=0;i<chunk;i++) kputc((char)tmp[i]);
            } else if(n->dev==DEV_NULL){}
            else if(n->dev==DEV_FB0) return -22; /* use mmap() for framebuffer */
            done+=chunk;
        }
        return (int)count;
    }
    if(n->type==VN_FILE){
        if(!n->writable) return -13;
        if(fds[fd].off + count > n->cap){
            u64 newcap = fds[fd].off+count+4096;
            u8 *nb = kmalloc(newcap); if(!nb) return -12;
            if(n->data && n->size) memcpy(nb,n->data,n->size);
            n->data=nb; n->cap=newcap;
        }
        if(copy_from_user(n->data+fds[fd].off, bufptr, count)!=0) return -14;
        fds[fd].off += count;
        if(fds[fd].off > n->size) n->size=fds[fd].off;
        return (int)count;
    }
    return -9;
}

static int sys_read(int fd, u64 bufptr, u64 count){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -9;
    if(count==0) return 0;
    if(!vmm_user_mapped(bufptr,count)) return -14;
    VfsNode *n=fds[fd].node;
    if(n->type==VN_DEV){
        if(n->dev==DEV_NULL) return 0;
        if(n->dev==DEV_ZERO){
            u8 tmp[256]; memset(tmp,0,sizeof(tmp));
            u64 done=0;
            while(done<count){
                u64 chunk=count-done; if(chunk>sizeof(tmp)) chunk=sizeof(tmp);
                if(copy_to_user(bufptr+done,tmp,chunk)!=0) return -14;
                done+=chunk;
            }
            return (int)count;
        }
        if(n->dev==DEV_CONSOLE) return 0;
        if(n->dev==DEV_FB0) return -22; /* use mmap() for framebuffer */
        if(n->dev==DEV_RANDOM){
            u8 tmp[256];
            u64 done=0;
            while(done<count){
                u64 chunk=count-done; if(chunk>sizeof(tmp)) chunk=sizeof(tmp);
                for(u64 i=0;i<chunk;i++) tmp[i]=(u8)(ticks*131+i*17+done);
                if(copy_to_user(bufptr+done,tmp,chunk)!=0) return -14;
                done+=chunk;
            }
            return (int)count;
        }
        return 0;
    }
    if(n->type==VN_FILE){
        u64 avail = (fds[fd].off < n->size) ? (n->size - fds[fd].off) : 0;
        u64 toread = count < avail ? count : avail;
        if(toread==0) return 0;
        if(copy_to_user(bufptr, n->data + fds[fd].off, toread)!=0) return -14;
        fds[fd].off += toread;
        return (int)toread;
    }
    return -9;
}

static i64 sys_open(u64 pathptr, int flags, int mode){
    (void)mode;
    char kpath[512];
    u64 i=0; int ok=1;
    for(; i<511; i++){
        u64 pa=vmm_user_pa(pathptr+i);
        if(!pa){ ok=0; break; }
        char c=((char*)(usize)pa)[0];
        kpath[i]=c;
        if(c==0) break;
    }
    if(!ok) return -14;
    kpath[511]=0;
    char canon[512];
    path_canon(kpath,canon,cwd);
    VfsNode *node=root_dir;
    if(strcmp(canon,"/")!=0){
        char buf[512]; strcpy(buf,canon+1);
        char *q=buf; VfsNode *cur=root_dir;
        while(*q && cur){
            while(*q=='/') q++;
            if(!*q) break;
            char *start=q;
            while(*q && *q!='/') q++;
            char saved=0; if(*q){ saved=*q; *q=0; }
            VfsNode *child=vfs_child_find(cur,start);
            cur=child;
            if(saved){ *q=saved; q++; }
        }
        node=cur;
    }
    if(!node){
        if(flags & 0x00000200){
            VfsNode *n=vfs_mkfile(root_dir, kpath, NULL, 0, 1);
            if(!n) return -12;
            node=n;
        } else return -2;
    }
    int fd=fd_alloc(); if(fd<0) return -24;
    fds[fd].used=1; fds[fd].node=node; fds[fd].off=0; fds[fd].flags=flags;
    if((flags & 0x00000400) && node->type==VN_FILE && node->writable){ node->size=0; fds[fd].off=0; }
    return fd;
}

static int sys_ioctl(int fd, u64 request, u64 argp){
    if(fd<0 || fd>=MAX_FDS || !fds[fd].used) return -9;
    VfsNode *node=fds[fd].node;
    if(node && node->type==VN_DEV && node->dev==DEV_FB0 && request==XM_FB_IOCTL_GETINFO)
        return fb_get_info(argp);
    return -25;
}

static int sys_close(int fd){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -9;
    fds[fd].used=0; fds[fd].node=NULL; return 0;
}

static i64 sys_lseek(int fd, i64 off, int whence){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -9;
    VfsNode *n=fds[fd].node;
    i64 base=0;
    if(whence==1) base=(i64)fds[fd].off;
    else if(whence==2) base=(i64)n->size;
    else if(whence!=0) return -22;
    i64 noff=base+off;
    if(noff<0) return -22;
    fds[fd].off=(u64)noff;
    return noff;
}

static int sys_access(u64 pathptr, int mode){
    (void)mode;
    char kpath[512]; int ok=1; u64 i;
    for(i=0;i<511;i++){ u64 pa=vmm_user_pa(pathptr+i); if(!pa){ok=0;break;} char c=((char*)(usize)pa)[0]; kpath[i]=c; if(c==0) break; }
    if(!ok) return -14;
    kpath[511]=0;
    char canon[512]; path_canon(kpath,canon,cwd);
    VfsNode *node=root_dir;
    if(strcmp(canon,"/")!=0){
        char buf[512]; strcpy(buf,canon+1);
        char *q=buf; VfsNode *cur=root_dir;
        while(*q && cur){
            while(*q=='/') q++;
            if(!*q) break;
            char *start=q;
            while(*q && *q!='/') q++;
            char saved=0; if(*q){ saved=*q; *q=0; }
            VfsNode *child=vfs_child_find(cur,start);
            cur=child;
            if(saved){ *q=saved; q++; }
        }
        node=cur;
    }
    if(!node) return -2;
    return 0;
}

static int sys_chdir(u64 pathptr){
    char kpath[512]; int ok=1; u64 i;
    for(i=0;i<511;i++){ u64 pa=vmm_user_pa(pathptr+i); if(!pa){ok=0;break;} char c=((char*)(usize)pa)[0]; kpath[i]=c; if(c==0) break; }
    if(!ok) return -14;
    kpath[511]=0;
    char canon[512]; path_canon(kpath,canon,cwd);
    VfsNode *node=root_dir;
    if(strcmp(canon,"/")!=0){
        char buf[512]; strcpy(buf,canon+1);
        char *q=buf; VfsNode *cur=root_dir;
        while(*q && cur){
            while(*q=='/') q++;
            if(!*q) break;
            char *start=q;
            while(*q && *q!='/') q++;
            char saved=0; if(*q){ saved=*q; *q=0; }
            VfsNode *child=vfs_child_find(cur,start);
            cur=child;
            if(saved){ *q=saved; q++; }
        }
        node=cur;
    }
    if(!node || node->type!=VN_DIR) return -20;
    strcpy(cwd,canon);
    return 0;
}

static u64 sys_mmap(u64 addr, u64 len, int prot, int flags, int fd, i64 off){
    if(len==0 || len > (1ULL<<30) || off < 0)
        return (u64)-22;
    if(((u64)off & 0xFFFULL) != 0) return (u64)-22;
    u64 pages=(len+4095ULL)/4096ULL;
    if(pages==0 || pages > (1ULL<<18)) return (u64)-22;

    u64 base;
    if(addr) base=addr & ~0xFFFULL;
    else base=mmap_next;
    u64 span=pages*4096ULL;
    if(base < 0x40000000ULL || base >= 0x80000000ULL || span > 0x80000000ULL-base)
        return (u64)-12;
    if(!addr) mmap_next=base+span;

    VfsNode *node=NULL;
    if(fd>=0 && fd<MAX_FDS && fds[fd].used) node=fds[fd].node;
    int is_fb=(node && node->type==VN_DEV && node->dev==DEV_FB0);
    if(is_fb){
        if(!fb_ready) return (u64)-19;
        if(!(flags & 0x1)) return (u64)-22; /* GOP mapping must be MAP_SHARED. */
        if(prot & 0x4) return (u64)-13;     /* never executable */
        u64 file_off=(u64)off;
        if(file_off > fb_bytes || len > fb_bytes-file_off) return (u64)-22;
        u64 pte_flags=0x5ULL | FB_CACHE_UC_FLAGS; /* present + user + UC */
        if(prot & 0x2) pte_flags |= 0x2ULL;
        /* Check the whole range before changing any PTEs. */
        for(u64 i=0;i<pages;i++)
            if(vmm_user_pa(base+i*4096ULL)) return (u64)-17;
        for(u64 i=0;i<pages;i++){
            u64 va=base+i*4096ULL;
            u64 pa=fb_phys+file_off+i*4096ULL;
            if(pa >= (1ULL<<52) || vmm_map_user(va,pa,pte_flags)!=0) return (u64)-12;
        }
        return base;
    }

    /* Anonymous and regular-file mappings remain backed by ordinary RAM pages. */
    u64 pte_flags=0x5ULL;
    if(prot & 0x2) pte_flags |= 0x2ULL;
    for(u64 i=0;i<pages;i++){
        u64 va=base+i*4096ULL;
        if(vmm_user_pa(va)) continue;
        u64 pa=pm_alloc_page(); if(!pa) return (u64)-12;
        u8 *q=(u8*)(usize)pa; for(int j=0;j<4096;j++) q[j]=0;
        if(!(flags & 0x1000) && node && node->type==VN_FILE && node->data){
            u64 foff=(u64)off+i*4096ULL;
            if(foff<node->size){
                u64 chunk=node->size-foff; if(chunk>4096) chunk=4096;
                memcpy(q,node->data+foff,chunk);
            }
        }
        if(vmm_map_user(va,pa,pte_flags)!=0) return (u64)-12;
    }
    return base;
}

static int sys_munmap(u64 addr, u64 len){
    if(len==0) return 0;
    if(addr+len < addr || addr+len > (~0ULL-4095ULL)) return -22;
    u64 end=(addr+len+4095ULL)&~4095ULL;
    if(end < addr || end > 0x80000000ULL || addr < 0x40000000ULL) return -22;
    for(u64 a=addr & ~0xFFFULL; a < end; a+=0x1000ULL){
        int pdi=(a>>21)&0x1FF;
        if(!(user_pd[pdi]&1)) continue;
        u64 *pt=(u64*)(usize)(user_pd[pdi]&~0xFFF);
        int pti=(a>>12)&0x1FF;
        pt[pti]=0;
        invlpg(a);
    }
    __asm__ volatile("mov %0, %%cr3" :: "r"(pml4) : "memory");
    return 0;
}
static int sys_brk(u64 newbrk){
    if(newbrk==0) return 0;
    if(newbrk < brk_base) newbrk=brk_base;
    u64 cur=brk_cur;
    u64 ncur = (newbrk+4095)&~4095;
    for(u64 a=(cur & ~0xFFF); a < ncur; a+=0x1000){
        if(vmm_user_pa(a)) continue;
                    u64 pa = pm_alloc_page();             if(!pa) return -12;

            if(vmm_map_user(a,pa,7)!=0) return -12;
    }
    brk_cur=ncur;
    return 0;
}
static int sys_uname(u64 bufptr){
    char *fields[5] = { "FreeBSD", "xmicro-nano", "14.0-RELEASE", "Xmicro nanokernel", "amd64" };
    if(!vmm_user_mapped(bufptr, 5*256)) return -14;
    for(int f=0;f<5;f++){
        char tmp[256]; memset(tmp,0,256); strcpy(tmp,fields[f]);
        if(copy_to_user(bufptr + f*256, tmp, 256)!=0) return -14;
    }
    return 0;
}
static int sys_clock_gettime(int clkid, u64 tsptr){
    (void)clkid;
    if(!vmm_user_mapped(tsptr,16)) return -14;
    i64 sec = (i64)(ticks / 100);
    i64 nsec = (i64)((ticks % 100)*10000000);
    if(copy_to_user(tsptr, &sec, 8)!=0) return -14;
    if(copy_to_user(tsptr+8, &nsec, 8)!=0) return -14;
    return 0;
}
static int sys_nanosleep(u64 reqptr, u64 remptr){
    u64 sec=0,nsec=0;
    if(copy_from_user(&sec,reqptr,8)!=0) return -14;
    if(copy_from_user(&nsec,reqptr+8,8)!=0) return -14;
    u64 target = ticks + sec*100 + (nsec+9999999)/10000000;
    while(ticks < target){
        __asm__ volatile("sti; hlt; cli");
    }
    if(remptr) { u64 z=0; copy_to_user(remptr,&z,8); copy_to_user(remptr+8,&z,8); }
    return 0;
}
static int sys_exit(int code){
    kprintf("init exited with status %d\n", code);
    proc_exited=1; exit_code=code;
    for(;;) __asm__ volatile("hlt");
    return 0;
}
static int sys_getpid(void){ return 1; }
static int sys_getppid(void){ return 0; }
static int sys_getuid(void){ return 1000; }
static int sys_geteuid(void){ return 1000; }
static int sys_getgid(void){ return 1000; }
static int sys_getegid(void){ return 1000; }
static int sys_sched_yield(void){ return 0; }

/* helpers: strcat */
static char *strcat(char *d,const char *s){ char *r=d; while(*d)d++; while((*d++=*s++)); return r; }

/* ---------------- ELF loader ---------------- */
static int elf_load(VfsNode *node, char **argv, char **envp){
    if(!node || node->type!=VN_FILE) return -2;
    u8 *data=node->data; u64 sz=node->size;
    if(sz < 64) return -8;
    if(data[0]!=0x7f || data[1]!='E' || data[2]!='L' || data[3]!='F') return -8;
    if(data[4]!=2 || data[5]!=1) return -8;
    if(data[18]!=62) return -8;
    u8 osabi=data[7];
    if(osabi != 0 && osabi != 9) return -8;
    u16 e_type = *(u16*)(data+16);
    u64 e_entry = *(u64*)(data+24);
    u64 e_phoff = *(u64*)(data+32);
    u16 e_phentsize = *(u16*)(data+54);
    u16 e_phnum = *(u16*)(data+56);
    u64 base = 0;
    if(e_type == 3) base = 0x40000000ULL;
    else if(e_type == 2) base = 0;
    else return -8;
    vmm_clear_user();
    brk_cur=brk_base;
    mmap_next=0x50000000ULL;
    for(int i=0;i<e_phnum;i++){
        u8 *ph = data + e_phoff + i*e_phentsize;
        u32 p_type = *(u32*)ph;
        if(p_type != 1) continue;
        u64 p_offset = *(u64*)(ph+8);
        u64 p_vaddr = *(u64*)(ph+16);
        u64 p_filesz = *(u64*)(ph+32);
        u64 p_memsz = *(u64*)(ph+40);
        u64 vaddr = base + p_vaddr;
        if(vaddr < 0x40000000ULL || vaddr + p_memsz > 0x7F000000ULL) continue;
        u64 start = vaddr & ~0xFFF;
        u64 end = (vaddr + p_memsz + 4095) & ~0xFFF;
        for(u64 va=start; va<end; va+=0x1000){
            if(vmm_user_pa(va)) continue;
            u64 pa = pm_alloc_page();             if(!pa) return -12;

            if(vmm_map_user(va,pa,7)!=0) return -12;
        }
        for(u64 va=vaddr; va < vaddr+p_memsz; va++){
            u64 pa=vmm_user_pa(va); if(!pa) return -12;
            ((u8*)(usize)pa)[0]=0;
        }
        for(u64 j=0;j<p_filesz;j++){
            u64 va=vaddr+j;
            u64 pa=vmm_user_pa(va);
            ((u8*)(usize)pa)[0] = data[p_offset+j];
        }
    }
    u64 entry = base + e_entry;
    /* stack */
    u64 stack_top = 0x7FF00000ULL;
    u64 stack_size = 0x40000;
    for(u64 a = stack_top - stack_size; a < stack_top; a += 0x1000){
        if(vmm_user_pa(a)) continue;
        u64 pa = pm_alloc_page(); if(!pa) return -12;
        if(vmm_map_user(a,pa,7)!=0) return -12;
    }
    int argc=0; while(argv && argv[argc]) argc++;
    int envc=0; while(envp && envp[envc]) envc++;
    char *kargv[32]; char *kenvp[32];
    for(int i=0;i<argc && i<31;i++) kargv[i]=argv[i];
    kargv[argc]=NULL;
    for(int i=0;i<envc && i<31;i++) kenvp[i]=envp[i];
    kenvp[envc]=NULL;
    u64 sp = stack_top;
    u64 argv_user[32]; u64 envp_user[32];
    for(int i=0;i<argc;i++){
        size_t l = strlen(kargv[i])+1;
        sp -= l;
        sp &= ~0x7ULL;
        if(copy_to_user(sp, kargv[i], l)!=0) return -14;
        argv_user[i]=sp;
    }
    argv_user[argc]=0;
    for(int i=0;i<envc;i++){
        size_t l = strlen(kenvp[i])+1;
        sp -= l;
        sp &= ~0x7ULL;
        if(copy_to_user(sp, kenvp[i], l)!=0) return -14;
        envp_user[i]=sp;
    }
    envp_user[envc]=0;
    u64 total_qwords = 1 + (argc+1) + (envc+1);
    sp -= total_qwords*8;
    sp &= ~0xFULL;
    u64 p = sp;
    u64 argc64 = argc;
    copy_to_user(p, &argc64, 8); p+=8;
    for(int i=0;i<=argc;i++){ u64 v=argv_user[i]; copy_to_user(p,&v,8); p+=8; }
    for(int i=0;i<=envc;i++){ u64 v=envp_user[i]; copy_to_user(p,&v,8); p+=8; }
    u64 user_sp = sp;
    __asm__ volatile(
        "mov %0, %%rdi\n"
        "mov %1, %%rsi\n"
        "mov $0x202, %%rdx\n"
        "jmp user_enter\n"
        :: "r"(entry), "r"(user_sp) : "memory");
    __builtin_unreachable();
}

__asm__(
".global user_enter\n"
"user_enter:\n"
" pushq $0x2b\n"
" pushq %rsi\n"
" pushq %rdx\n"
" pushq $0x33\n"
" pushq %rdi\n"
" xor %rax,%rax\n xor %rbx,%rbx\n xor %rcx,%rcx\n xor %rdx,%rdx\n"
" xor %rsi,%rsi\n xor %rdi,%rdi\n xor %rbp,%rbp\n"
" xor %r8,%r8\n xor %r9,%r9\n xor %r10,%r10\n xor %r11,%r11\n"
" xor %r12,%r12\n xor %r13,%r13\n xor %r14,%r14\n xor %r15,%r15\n"
" iretq\n"
);

/* ---------------- syscall entry & dispatch ---------------- */
u64 sc_num=0;
__attribute__((used)) u64 sc_user_rsp=0;
__attribute__((used)) u64 sc_user_rip=0;
__attribute__((used)) u64 sc_user_rflags=0;
u64 sc_args[6];
u64 sc_ret2=0;
int sc_cf=0;

u64 syscall_dispatch(void){
    u64 num = sc_num;
    sc_cf=0; sc_ret2=0;
    i64 r=0;
    switch((int)num){
        case 1: sys_exit((int)sc_args[0]); break;
        case 3: r=sys_read((int)sc_args[0], sc_args[1], sc_args[2]); break;
        case 4: r=sys_write((int)sc_args[0], sc_args[1], sc_args[2]); break;
        case 5: r=sys_open(sc_args[0], (int)sc_args[1], (int)sc_args[2]); break;
        case 6: r=sys_close((int)sc_args[0]); break;
        case 7: r=-38; break; /* ENOSYS wait4 */
        case 9: r=-38; break;
        case 10: r=-38; break;
        case 12: r=sys_chdir(sc_args[0]); break;
        case 17: r=sys_brk(sc_args[0]); break;
        case 19: r=-38; break;
        case 20: r=sys_getpid(); break;
        case 24: r=sys_getuid(); break;
        case 25: r=sys_geteuid(); break;
        case 33: r=sys_access(sc_args[0], (int)sc_args[1]); break;
        case 39: r=sys_getppid(); break;
        case 41: r=-38; break;
        case 43: r=sys_getegid(); break;
        case 47: r=sys_getgid(); break;
        case 53: r=-38; break;
        case 54: r=sys_ioctl((int)sc_args[0], sc_args[1], sc_args[2]); break;
        case 59: {
            /* execve: copy path and argv/envp pointers (already user) */
            /* We'll just attempt load from path */
            char kpath[512]; int ok=1; u64 i;
            for(i=0;i<511;i++){ u64 pa=vmm_user_pa(sc_args[0]+i); if(!pa){ok=0;break;} char c=((char*)(usize)pa)[0]; kpath[i]=c; if(c==0) break; }
            if(!ok){ r=-14; break; }
            kpath[511]=0;
            VfsNode *node=vfs_lookup(kpath);
            if(!node){ r=-2; break; }
            /* argv/envp are user pointers arrays; pass through */
            char **argv = (char**)sc_args[1];
            char **envp = (char**)sc_args[2];
            elf_load(node, argv, envp);
            /* if returns, error */
            r=-8; break;
        }
        case 60: r=0; break; /* umask */
        case 73: r=sys_munmap(sc_args[0], sc_args[1]); break;
        case 74: r=0; break; /* mprotect */
        case 232: r=sys_clock_gettime((int)sc_args[0], sc_args[1]); break;
        case 240: r=sys_nanosleep(sc_args[0], sc_args[1]); break;
        case 331: r=sys_sched_yield(); break;
        case 477: r=sys_mmap(sc_args[0], sc_args[1], (int)sc_args[2], (int)sc_args[3], (int)sc_args[4], (i64)sc_args[5]); break;
        case 478: r=sys_lseek((int)sc_args[0], (i64)sc_args[1], (int)sc_args[2]); break;
        case 164: r=sys_uname(sc_args[0]); break;
        default: r=-38; break;
    }
    if(r<0){ sc_cf=1; return (u64)(-r); }
    return (u64)r;
}

__asm__(
".global syscall_entry\n"
"syscall_entry:\n"
" mov %rsp, sc_user_rsp(%rip)\n"
" mov %rcx, sc_user_rip(%rip)\n"
" mov %r11, sc_user_rflags(%rip)\n"
" mov %rdi, sc_args+0(%rip)\n"
" mov %rsi, sc_args+8(%rip)\n"
" mov %rdx, sc_args+16(%rip)\n"
" mov %r10, sc_args+24(%rip)\n"
" mov %r8,  sc_args+32(%rip)\n"
" mov %r9,  sc_args+40(%rip)\n"
" mov %rax, sc_num(%rip)\n"
" lea syscall_stack+32768(%rip), %rsp\n"
" push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n push %r15\n"
" call syscall_dispatch\n"
" mov %rax, %r8\n"
" mov sc_ret2(%rip), %rdx\n"
" pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n pop %rbx\n"
" mov %r8, %rax\n"
" mov sc_user_rsp(%rip), %rsp\n"
" mov sc_user_rflags(%rip), %r11\n"
" andq $-2, %r11\n"
" orq sc_cf(%rip), %r11\n"
" mov sc_user_rip(%rip), %rcx\n"
" sysretq\n"
);

/* ---------------- kernel main ---------------- */
__asm__(
".section .text.entry\n"
".global _start\n"
"_start:\n"
" cli\n"
" mov %rdi, %r12\n"
" lea stack_top(%rip), %rsp\n"
" xor %rbp, %rbp\n"
" and $-16, %rsp\n"
" mov %r12, %rdi\n"
" call kernel_main\n"
"1: hlt\n jmp 1b\n"
);

u8 kernel_stack[65536] __attribute__((aligned(16), used));
/* alias for linker symbol stack_top */
__asm__(".global stack_top\n stack_top = kernel_stack + 65536\n");

void kernel_main(boot_info_t *bi){
    serial_init();
    kprintf("Xmicro nanokernel starting\n");
    if(bi && bi->magic == BOOT_MAGIC && bi->version >= 3 && bi->fb_addr)
        kprintf("GOP: v3 descriptor received\n");
    else
        kprintf("GOP: no v3 framebuffer descriptor; serial-only mode\n");
    mm_init(bi);
    paging_init();
    fb_init(bi);
    gdt_init();
    pic_init();
    timer_init();
    idt_init();
    /* syscall MSRs */
    wrmsr(0xC0000080, rdmsr(0xC0000080) | 1);
    wrmsr(0xC0000081, (0x23ULL<<48) | (0x10ULL<<32));
    extern void syscall_entry(void);
    wrmsr(0xC0000082, (u64)(usize)syscall_entry);
    wrmsr(0xC0000084, 0x200);
    /* VFS */
    vfs_init(bi);
    /* init fds 0,1,2 -> console */
    for(int i=0;i<3;i++){ fds[i].used=1; fds[i].node=console_node; fds[i].flags=(i==0?0:1); fds[i].off=0; }
    strcpy(cwd,"/");
    kprintf("VFS ready; modules=%u\n", bi->module_count);
    /* try xserver first, then init */
    const char *prog = "/bin/xmicro";
    VfsNode *initnode = vfs_lookup(prog);
    if(!initnode){ prog = "/bin/init"; initnode = vfs_lookup(prog); }
    if(initnode){
        char *argv[] = { (char*)prog, NULL };
        char *envp[] = { "PATH=/bin:/sbin:/usr/bin:/usr/sbin", "DISPLAY=:99", NULL };
        kprintf("launching %s\n", argv[0]);
        elf_load(initnode, argv, envp);
    }
    kprintf("kernel halted\n");
    for(;;) __asm__ volatile("hlt");
}

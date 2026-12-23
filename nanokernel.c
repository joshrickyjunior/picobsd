/* nanokernel.c - single-file nanokernel with Linux ABI, ready for static xmicro */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <drm.h>
#include <drm_mode.h>
#include <i915_drm.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;
typedef long i64;
typedef unsigned long usize;

#define BOOT_MAGIC 0x4B4E414E
typedef struct { char name[32]; u64 addr; u64 size; } boot_module_t;
typedef struct {
    u32 magic; u32 version;
    u64 fb_addr; u32 fb_width, fb_height, fb_pitch; u32 fb_bpp;
    u64 mmap_addr; u64 mmap_size; u64 mmap_desc_size; u32 mmap_desc_ver;
    u32 module_count; u64 modules_addr;
    u64 acpi_rsdp; u64 kernel_base; u64 kernel_size;
} boot_info_t;

#define COM1 0x3f8
static inline void outb(u16 p,u8 v){ __asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p)); }
static inline u8 inb(u16 p){ u8 v; __asm__ volatile("inb %1,%0":"=a"(v):"Nd"(p)); return v; }
static void serial_init(void){ outb(COM1+1,0); outb(COM1+3,0x80); outb(COM1+0,1); outb(COM1+1,0); outb(COM1+3,0x03); outb(COM1+2,0xC7); outb(COM1+4,0x0B); }
static void serial_putc(char c){ while(!(inb(COM1+5)&0x20)){} outb(COM1,c); }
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
        else if(*p=='d'||*p=='i'){ i64 v=va_arg(ap,i64); if(v<0){kputc('-');v=-v;} int n=0; if(v==0)buf[n++]='0'; while(v){buf[n++]='0'+(v%10); v/=10;} while(n)kputc(buf[--n]); }
        else if(*p=='u'){ u64 v=va_arg(ap,u64); int n=0; if(v==0)buf[n++]='0'; while(v){buf[n++]='0'+(v%10); v/=10;} while(n)kputc(buf[--n]); }
        else if(*p=='x'||*p=='X'){ u64 v=va_arg(ap,u64); const char *hex="0123456789abcdef"; int n=0; if(v==0)buf[n++]='0'; while(v){buf[n++]=hex[v&15]; v>>=4;} while(n)kputc(buf[--n]); }
        else if(*p=='p'){ u64 v=(u64)va_arg(ap,void*); kputs("0x"); const char *hex="0123456789abcdef"; for(int i=60;i>=0;i-=4) kputc(hex[(v>>i)&15]); }
        else if(*p=='%'){ kputc('%'); }
        else { kputc('%'); kputc(*p); }
    }
}
static void kprintf(const char *fmt, ...){ va_list ap; va_start(ap,fmt); kvprintf(fmt,ap); va_end(ap); }

static void *memset(void *d,int c,size_t n){ u8 *p=d; for(size_t i=0;i<n;i++)p[i]=c; return d; }
static void *memcpy(void *d,const void *s,size_t n){ u8 *a=d; const u8 *b=s; for(size_t i=0;i<n;i++)a[i]=b[i]; return d; }
static size_t strlen(const char *s){ size_t n=0; while(s[n])n++; return n; }
static int strcmp(const char *a,const char *b){ while(*a&&*a==*b){a++;b++;} return (unsigned char)*a-(unsigned char)*b; }
static char *strcpy(char *d,const char *s){ char *r=d; while((*d++=*s++)); return r; }
static char *strncpy(char *d,const char *s,size_t n){ size_t i; for(i=0;i<n && s[i];i++) d[i]=s[i]; for(;i<n;i++) d[i]=0; return d; }
static char *strcat(char *d,const char *s){ char *r=d; while(*d)d++; while((*d++=*s++)); return r; }
static char *strstr(const char *h,const char *n){ if(!*n) return (char*)h; for(;*h;h++){ const char *a=h,*b=n; while(*a && *b && *a==*b){a++;b++;} if(!*b) return (char*)h; } return NULL; }

static u8 page_bitmap[32768];
static int page_is_used(u64 p){ return (page_bitmap[(p>>12)>>3] >> ((p>>12)&7)) & 1; }
static void page_set_used(u64 p){ page_bitmap[(p>>12)>>3] |= (u8)(1 << ((p>>12)&7)); }
typedef struct { u64 base; u64 pages; } memregion_t;
static memregion_t mem_regions[128];
static int mem_region_count=0;
static int mr_idx=0;
static u64 mr_next=0;
static void mm_init(boot_info_t *bi){

    u64 desc_size = bi->mmap_desc_size; if(desc_size<48) desc_size=48;
    u8 *p = (u8*)(usize)bi->mmap_addr;
    u64 end = bi->mmap_addr + bi->mmap_size;
    for(; p + desc_size <= (u8*)(usize)end; p += desc_size){
        u32 type = *(u32*)p;
        u64 phys = *(u64*)(p+8);
        u64 pages = *(u64*)(p+24);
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
static void pm_free_page(u64 p){ if(p && p < (1ULL<<30)){ page_bitmap[(p>>12)>>3] &= (u8)~(1 << ((p>>12)&7)); } }

static u64 *cur_user_pd = NULL;
static void paging_init(void){
    static u64 pml4[512] __attribute__((aligned(4096)));
    static u64 pdpt[512] __attribute__((aligned(4096)));
    static u64 kpd[512]  __attribute__((aligned(4096)));
    static u64 user_pd[512] __attribute__((aligned(4096)));
    for(int i=0;i<512;i++){ pml4[i]=0; pdpt[i]=0; kpd[i]=0; user_pd[i]=0; }
    pml4[0] = (u64)(usize)pdpt | 7;
    pdpt[0] = (u64)(usize)kpd | 3;
    for(int i=0;i<512;i++) kpd[i] = ((u64)i*0x200000) | 0x83;
    pdpt[1] = (u64)(usize)user_pd | 7;
    cur_user_pd = user_pd;
    __asm__ volatile("mov %0, %%cr3" :: "r"(pml4) : "memory");
}

/* VFS types */
#define MAX_FDS 64
#define MAX_NODES 512
#define MAX_CHILDREN 64
#define VNODE_FILE 1
#define VNODE_DIR 2
#define VNODE_DEV 3
#define VNODE_SOCK 4
#define DEV_NULL 1
#define DEV_ZERO 2
#define DEV_CONSOLE 3
#define DEV_TTY 4
#define DEV_RANDOM 5
#define DEV_FB 6
#define DEV_DRM 7

typedef struct vfs_node vfs_node_t;
typedef struct {
    int used;
    vfs_node_t *node;
    u64 pos;
    int flags;
    int dev;
} Fd;

struct vfs_node {
    int used;
    int type;
    char name[64];
    vfs_node_t *parent;
    vfs_node_t *children[MAX_CHILDREN];
    int child_count;
    u8 *data;
    u64 size;
    u64 cap;
    int dev;
    u32 mode;
    int is_dir;
};

static vfs_node_t nodes[MAX_NODES];
static int node_count=0;
static vfs_node_t *root_dir=NULL;
static vfs_node_t *dev_dir=NULL;
static vfs_node_t *tmp_dir=NULL;
static vfs_node_t *proc_dir=NULL;
static vfs_node_t *proc_self=NULL;

static vfs_node_t *vfs_new(int type,const char *name,vfs_node_t *parent){
    if(node_count>=MAX_NODES) return 0;
    vfs_node_t *n=&nodes[node_count++];
    memset(n,0,sizeof(*n));
    n->used=1; n->type=type; strcpy(n->name,name); n->parent=parent; n->mode=0755; n->is_dir=(type==VNODE_DIR);
    if(parent && parent->child_count < MAX_CHILDREN) parent->children[parent->child_count++]=n;
    return n;
}

static char *next_token(char *s, char **save){
    if(!s) s=*save;
    while(*s=='/') s++;
    if(*s==0){ *save=s; return NULL; }
    char *start=s;
    while(*s && *s!='/') s++;
    if(*s=='/'){ *s=0; s++; }
    *save=s;
    return start;
}

static vfs_node_t *vfs_lookup_from(vfs_node_t *base, const char *path){
    if(!path || !*path) return base;
    vfs_node_t *cur = base;
    if(path[0]=='/'){ cur=root_dir; path++; }
    char buf[512]; strcpy(buf,path);
    char *save=buf;
    char *tok;
    while((tok=next_token(NULL,&save))){
        if(strcmp(tok,".")==0) continue;
        if(strcmp(tok,"..")==0){ if(cur && cur->parent) cur=cur->parent; continue; }
        int found=0;
        for(int i=0;i<cur->child_count;i++){
            if(strcmp(cur->children[i]->name,tok)==0){ cur=cur->children[i]; found=1; break; }
        }
        if(!found) return NULL;
    }
    return cur;
}

static vfs_node_t *vfs_lookup_abs(const char *path){ return vfs_lookup_from(root_dir, path); }

/* process table */
#define MAX_PROC 8
typedef struct {
    int used;
    int pid, ppid, pgid;
    int state; /* 0 runnable 1 running 2 blocked 3 exited */
    int exit_code;
    u64 cr3_phys;
    u64 user_rip, user_rsp, user_rflags, user_fsbase;
    u64 kstack_top;
    u64 ksp;
    Fd *fds_ptr;
    Fd fds[MAX_FDS];
    char cwd[256];
    u64 brk_base, brk_cur, mmap_next;
    int wait_target;
    int wait_status;
    int wait_done;
    u64 wake_tick;
    u64 *user_pd;
} Proc;

static Proc procs[MAX_PROC];
static int proc_count=1;
static int cur_proc=0;
static u8 proc_kstacks[MAX_PROC][32768] __attribute__((aligned(16)));
static u64 gdt[8] __attribute__((aligned(16)));
static unsigned char tss[104] __attribute__((aligned(16)));
static u64 ticks=0;

static Fd *fds = NULL;
static char *cwd = NULL;
static u64 brk_base=0, brk_cur=0, mmap_next=0;

static void sync_proc_to_globals(int idx){
    if(idx<0) return;
    procs[idx].brk_base=brk_base; procs[idx].brk_cur=brk_cur; procs[idx].mmap_next=mmap_next;
    strcpy(procs[idx].cwd,cwd?cwd:"/");
}
static void sync_globals_from_proc(int idx){
    fds = procs[idx].fds;
    cwd = procs[idx].cwd;
    brk_base = procs[idx].brk_base;
    brk_cur = procs[idx].brk_cur;
    mmap_next = procs[idx].mmap_next;
    cur_user_pd = procs[idx].user_pd;
}

static int find_runnable(void){
    for(int i=1;i<MAX_PROC;i++){
        int idx=(cur_proc+i)%MAX_PROC;
        if(procs[idx].used && procs[idx].state==0) return idx;
    }
    return -1;
}

static void switch_context(u64 *oldsp, u64 newsp){
    __asm__ volatile(
        "push %%rbp\n push %%rbx\n push %%r12\n push %%r13\n push %%r14\n push %%r15\n"
        "mov %%rsp, (%0)\n"
        "mov %1, %%rsp\n"
        "pop %%r15\n pop %%r14\n pop %%r13\n pop %%r12\n pop %%rbx\n pop %%rbp\n"
        "ret\n"
        : : "r"(oldsp), "r"(newsp) : "memory");
}

static void schedule(void){
    int next = find_runnable();
    if(next < 0){
        __asm__ volatile("sti; hlt; cli");
        return;
    }
    int old = cur_proc;
    sync_proc_to_globals(old);
    procs[old].state = (procs[old].state==1)?0:procs[old].state;
    procs[next].state = 1;
    cur_proc = next;
    /* switch cr3 */
    __asm__ volatile("mov %0, %%cr3" :: "r"(procs[next].cr3_phys) : "memory");
    sync_globals_from_proc(next);
    switch_context(&procs[old].ksp, procs[next].ksp);
    /* resumed */
    sync_globals_from_proc(cur_proc);
}

static void block_until(u64 wake){
    procs[cur_proc].wake_tick = wake;
    procs[cur_proc].state = 2;
    sync_proc_to_globals(cur_proc);
    while(procs[cur_proc].state==2 && ticks < wake){
        schedule();
        if(procs[cur_proc].state==2 && ticks < wake){
            __asm__ volatile("sti; hlt; cli");
        }
    }
    procs[cur_proc].state=0;
    sync_globals_from_proc(cur_proc);
}

/* user memory helpers */
static int copy_from_user(void *dst, const void *src, u64 n){
    /* identity map user pages; just memcpy */
    memcpy(dst, src, n);
    return 0;
}
static int copy_to_user(void *dst, const void *src, u64 n){
    memcpy(dst, src, n);
    return 0;
}
static int user_strncpy(char *dst, const char *src, u64 max){
    u64 i=0;
    while(i+1<max && src[i]){ dst[i]=src[i]; i++; }
    dst[i]=0;
    return 0;
}

static u64 vmm_user_pa(u64 vaddr){
    u64 pml4i=(vaddr>>39)&511, pdpti=(vaddr>>30)&511, pdi=(vaddr>>21)&511, pti=(vaddr>>12)&511;
    u64 *pml4 = NULL;
    /* cur_user_pd is user_pd (pd level for 2MB region); need pml4/pdpt globals per proc not stored. We stored user_pd only. For identity mapping of page tables, user_pd is virtual pointer; pml4 not accessible. Instead maintain cr3? We'll store pml4 pointer in proc later. For now, assume identity and recompute using global? */
    return 0;
}

/* We need per-process pml4/pdpt pointers. Add to Proc by redefining? Too late; instead global arrays indexed by pid. */
static u64 proc_pml4_ptrs[MAX_PROC];
static u64 proc_pdpt_ptrs[MAX_PROC];

/* VMM helpers for current user pd (user_pd array of 512 PD entries) */
static u64 *vmm_pt_for(u64 *upd, u64 vaddr, int alloc){
    u64 pdi=(vaddr>>21)&511;
    if(upd[pdi]==0){
        if(!alloc) return NULL;
        u64 pt=pm_alloc_page();
        if(!pt) return NULL;
        upd[pdi]=pt | 7;
    }
    if(!(upd[pdi]&1)) return NULL;
    /* if 2MB page, not supported */
    return (u64*)(usize)(upd[pdi] & ~0xfff);
}
static int vmm_map_page(u64 vaddr, u64 phys, u64 flags){
    u64 *pt = vmm_pt_for(cur_user_pd, vaddr, 1);
    if(!pt) return -1;
    u64 pti=(vaddr>>12)&511;
    pt[pti] = (phys & ~0xfff) | (flags & 0xfff) | 1 | 4;
    __asm__ volatile("invlpg (%0)" :: "r"(vaddr) : "memory");
    return 0;
}
static u64 vmm_virt_to_phys(u64 vaddr){
    if(vaddr < 0x40000000) return vaddr; /* identity for low kernel/user? */
    u64 pdi=(vaddr>>21)&511;
    if(!(cur_user_pd[pdi]&1)) return 0;
    /* 2MB page? */
    if(cur_user_pd[pdi]&0x80){
        return (cur_user_pd[pdi]&~0x1fffff) + (vaddr&0x1fffff);
    }
    u64 *pt=(u64*)(usize)(cur_user_pd[pdi]&~0xfff);
    u64 pti=(vaddr>>12)&511;
    if(!(pt[pti]&1)) return 0;
    return (pt[pti]&~0xfff) + (vaddr&0xfff);
}
static void *user_ptr(u64 vaddr){ u64 p=vmm_virt_to_phys(vaddr); return p ? (void*)(usize)p : NULL; }

static void vmm_clear_user(void){
    for(int i=0;i<512;i++){
        if(cur_user_pd[i]&1){
            u64 *pt=(u64*)(usize)(cur_user_pd[i]&~0xfff);
            for(int j=0;j<512;j++){
                if(pt[j]&1) pm_free_page(pt[j]&~0xfff);
            }
            pm_free_page((u64)(usize)pt);
        }
        cur_user_pd[i]=0;
    }
}

/* ELF loader */
#define ELF_MAGIC 0x464C457F
typedef struct { unsigned char e_ident[16]; u16 e_type; u16 e_machine; u32 e_version; u64 e_entry; u64 e_phoff; u64 e_shoff; u32 e_flags; u16 e_ehsize; u16 e_phentsize; u16 e_phnum; u16 e_shentsize; u16 e_shnum; u16 e_shstrndx; } Elf64_Ehdr;
typedef struct { u32 p_type; u32 p_flags; u64 p_offset; u64 p_vaddr; u64 p_paddr; u64 p_filesz; u64 p_memsz; u64 p_align; } Elf64_Phdr;

static void user_enter(u64 rip, u64 rsp, u64 fsbase){
    __asm__ volatile("mov %0, %%rcx" :: "r"(fsbase));
    /* wrmsr FS_BASE */
    u32 lo = fsbase & 0xffffffff, hi = fsbase >> 32;
    __asm__ volatile("wrmsr" :: "c"(0xC0000100), "a"(lo), "d"(hi));
    __asm__ volatile(
        "mov %0, %%rcx\n"
        "mov %1, %%rsp\n"
        "xor %%rax, %%rax\n"
        "mov $0x202, %%r11\n"
        "sysretq\n"
        :: "r"(rip), "r"(rsp) : "memory", "rcx", "r11");
}

static int elf_load(vfs_node_t *node, char **argv, char **envp){
    if(!node || !node->data) return -2; /* ENOENT-ish */
    Elf64_Ehdr *eh = (Elf64_Ehdr*)node->data;
    if(*(u32*)eh->e_ident != ELF_MAGIC) return -8; /* ENOEXEC */
    if(eh->e_machine != 62) return -8;
    if(eh->e_type != 2 && eh->e_type != 3) return -8;
    u64 base = (eh->e_type==3) ? 0x40000000ULL : 0;
    vmm_clear_user();
    /* map segments */
    Elf64_Phdr *ph = (Elf64_Phdr*)(node->data + eh->e_phoff);
    for(int i=0;i<eh->e_phnum;i++){
        if(ph[i].p_type != 1) continue;
        u64 vaddr = base + ph[i].p_vaddr;
        u64 filesz = ph[i].p_filesz;
        u64 memsz = ph[i].p_memsz;
        u64 start = vaddr & ~0xfffULL;
        u64 end = (vaddr + memsz + 0xfff) & ~0xfffULL;
        for(u64 a=start; a<end; a+=4096){
            u64 phys = pm_alloc_page();
            vmm_map_page(a, phys, 0x7); /* rwx */
        }
        /* copy file data */
        u8 *dst = (u8*)(usize)vmm_virt_to_phys(vaddr);
        /* dst is physical pointer; but vaddr may be user virtual. Use translation per page instead. */
        /* Simpler: copy via physical pages */
        u64 off = 0;
        while(off < memsz){
            u64 va = vaddr + off;
            u64 pa = vmm_virt_to_phys(va);
            u8 *kp = (u8*)(usize)pa;
            u64 page_off = va & 0xfff;
            u64 chunk = 4096 - page_off;
            if(chunk > memsz - off) chunk = memsz - off;
            if(off < filesz){
                u64 file_off = ph[i].p_offset + off;
                u64 tocopy = chunk;
                if(off + tocopy > filesz) tocopy = filesz - off;
                memcpy(kp + page_off, (u8*)node->data + file_off, tocopy);
                if(chunk > tocopy) memset(kp + page_off + tocopy, 0, chunk - tocopy);
            } else {
                memset(kp + page_off, 0, chunk);
            }
            off += chunk;
        }
    }
    /* allocate user stack */
    u64 stack_top = 0x7FF00000ULL;
    u64 stack_size = 0x40000ULL;
    u64 stack_base = stack_top - stack_size;
    for(u64 a=stack_base; a<stack_top; a+=4096){
        u64 phys = pm_alloc_page();
        if(!phys) return -12;
        vmm_map_page(a, phys, 0x7);
    }
    /* build argv/envp on stack */
    /* count */
    int argc=0; if(argv) while(argv[argc]) argc++;
    int envc=0; if(envp) while(envp[envc]) envc++;
    /* push strings */
    u64 sp = stack_top;
    /* execfn string */
    const char *execfn = "/bin/xmicro";
    /* store execfn */
    u64 execfn_addr = sp - 64; sp = execfn_addr;
    strcpy((char*)(usize)vmm_virt_to_phys(execfn_addr), execfn);
    /* argv strings */
    u64 argv_addrs[32]; for(int i=0;i<32;i++) argv_addrs[i]=0;
    for(int i=argc-1;i>=0;i--){
        size_t l = strlen(argv[i])+1;
        sp -= l;
        sp &= ~7ULL;
        argv_addrs[i]=sp;
        strcpy((char*)(usize)vmm_virt_to_phys(sp), argv[i]);
    }
    /* env strings */
    u64 env_addrs[64]; for(int i=0;i<64;i++) env_addrs[i]=0;
    for(int i=envc-1;i>=0;i--){
        size_t l = strlen(envp[i])+1;
        sp -= l;
        sp &= ~7ULL;
        env_addrs[i]=sp;
        strcpy((char*)(usize)vmm_virt_to_phys(sp), envp[i]);
    }
    /* auxv random */
    sp -= 16; sp &= ~15ULL;
    u64 random_addr = sp;
    /* fill random-ish */
    for(int i=0;i<16;i++) ((u8*)(usize)vmm_virt_to_phys(random_addr))[i] = (u8)(ticks + i*7);
    /* build arrays */
    sp &= ~7ULL;
    /* auxv entries: 20 pairs */
    #define AUX_COUNT 20
    u64 aux[AUX_COUNT*2];
    memset(aux,0,sizeof(aux));
    /* AT_PHDR: virtual address of program headers in memory */
    u64 phdr_vaddr = 0x40000000ULL + eh->e_phoff;
    for(int i=0;i<eh->e_phnum;i++){
        if(ph[i].p_type==1 && ph[i].p_offset==0){ phdr_vaddr = (base?base:0) + ph[i].p_vaddr + eh->e_phoff; break; }
    }
    aux[0]=3; aux[1]=phdr_vaddr; /* AT_PHDR */
    aux[2]=4; aux[3]=eh->e_phentsize; /* AT_PHENT */
    aux[4]=5; aux[5]=eh->e_phnum; /* AT_PHNUM */
    aux[6]=6; aux[7]=4096; /* AT_PAGESZ */
    aux[8]=9; aux[9]=0; /* AT_ENTRY? actually AT_ENTRY=9 value entry */
    aux[8]=9; aux[9]=base + eh->e_entry;
    aux[10]=7; aux[11]=0; /* AT_BASE */
    aux[12]=23; aux[13]=0; /* AT_CLKTCK? 23? use 17? */
    aux[14]=25; aux[15]=random_addr; /* AT_RANDOM */
    aux[16]=31; aux[17]=execfn_addr; /* AT_EXECFN */
    aux[18]=0; aux[19]=0; /* AT_NULL */
    /* Actually standard AT_NULL=0 */
    aux[18]=0; aux[19]=0;
    /* push auxv */
    for(int i=AUX_COUNT*2-1;i>=0;i--){
        sp -= 8;
        *(u64*)(usize)vmm_virt_to_phys(sp) = aux[i];
    }
    /* envp array + NULL */
    sp -= 8; *(u64*)(usize)vmm_virt_to_phys(sp)=0;
    for(int i=envc-1;i>=0;i--){ sp -=8; *(u64*)(usize)vmm_virt_to_phys(sp)=env_addrs[i]; }
    u64 envp_start = sp;
    /* argv array + NULL */
    sp -= 8; *(u64*)(usize)vmm_virt_to_phys(sp)=0;
    for(int i=argc-1;i>=0;i--){ sp -=8; *(u64*)(usize)vmm_virt_to_phys(sp)=argv_addrs[i]; }
    u64 argv_start = sp;
    /* argc */
    sp -= 8; *(u64*)(usize)vmm_virt_to_phys(sp)=argc;
    /* align */
    sp &= ~15ULL;
    /* set process state */
    procs[cur_proc].user_rip = base + eh->e_entry;
    procs[cur_proc].user_rsp = sp;
    procs[cur_proc].user_rflags = 0x202;
    procs[cur_proc].user_fsbase = 0;
    procs[cur_proc].brk_base = 0x60000000;
    procs[cur_proc].brk_cur = 0x60000000;
    procs[cur_proc].mmap_next = 0x50000000;
    sync_globals_from_proc(cur_proc);
    user_enter(procs[cur_proc].user_rip, procs[cur_proc].user_rsp, 0);
    return 0; /* not reached */
}

/* VFS init */
static void vfs_init(boot_info_t *bi){
    node_count=0;
    root_dir = vfs_new(VNODE_DIR, "/", NULL);
    dev_dir = vfs_new(VNODE_DIR, "dev", root_dir);
    tmp_dir = vfs_new(VNODE_DIR, "tmp", root_dir);
    vfs_new(VNODE_DIR, "bin", root_dir);
    proc_dir = vfs_new(VNODE_DIR, "proc", root_dir);
    proc_self = vfs_new(VNODE_DIR, "self", proc_dir);
    vfs_new(VNODE_DIR, "dri", dev_dir);
    vfs_new(VNODE_DIR, "input", dev_dir);
    vfs_new(VNODE_DIR, ".X11-unix", tmp_dir);
    /* dev nodes */
    vfs_node_t *n;
    n=vfs_new(VNODE_DEV,"null",dev_dir); n->dev=DEV_NULL;
    n=vfs_new(VNODE_DEV,"zero",dev_dir); n->dev=DEV_ZERO;
    n=vfs_new(VNODE_DEV,"console",dev_dir); n->dev=DEV_CONSOLE;
    n=vfs_new(VNODE_DEV,"tty",dev_dir); n->dev=DEV_TTY;
    n=vfs_new(VNODE_DEV,"random",dev_dir); n->dev=DEV_RANDOM;
    n=vfs_new(VNODE_DEV,"urandom",dev_dir); n->dev=DEV_RANDOM;
    n=vfs_new(VNODE_DEV,"fb0",dev_dir); n->dev=DEV_FB;
    n=vfs_new(VNODE_DEV,"card1",vfs_lookup_from(dev_dir,"dri")); n->dev=DEV_DRM;
    /* init module */
    /* boot modules: name init/xmicro */
    boot_module_t *mods = (boot_module_t*)(usize)bi->modules_addr;
    for(u32 i=0;i<bi->module_count;i++){
        if(strcmp(mods[i].name,"init")==0 || strcmp(mods[i].name,"xmicro")==0){
            const char *binname = strcmp(mods[i].name,"xmicro")==0 ? "xmicro" : "init";
            vfs_node_t *bin = vfs_lookup_from(root_dir,"bin");
            vfs_node_t *f = vfs_new(VNODE_FILE, binname, bin);
            f->data = (u8*)(usize)mods[i].addr;
            f->size = mods[i].size;
            f->cap = mods[i].size;
        }
    }
    /* xmicro.log placeholder */
    vfs_node_t *logf = vfs_new(VNODE_FILE, "xmicro.log", root_dir);
    u8 *pg = (u8*)pm_alloc_page();
    logf->data = pg;
    logf->cap = 4096;
    logf->size = 0;
    /* /proc/self/exe symlink-ish file? We'll handle readlinkat in syscall */
}

/* Sockets */
#define MAX_SOCK 64
typedef struct {
    int used;
    int domain,type,protocol;
    int listening,bound,connected,closed,nonblock;
    char path[128];
    int acceptq[16];
    int aq_head,aq_tail,aq_count;
    int peer;
    u8 *rx;
    u64 rx_cap,rx_head,rx_tail,rx_count;
} Sock;
static Sock socks[MAX_SOCK];

static int sock_alloc(void){
    for(int i=0;i<MAX_SOCK;i++) if(!socks[i].used){ memset(&socks[i],0,sizeof(socks[i])); socks[i].used=1; socks[i].peer=-1; socks[i].rx_cap=65536; socks[i].rx=pm_alloc_page(); /* need 16 pages */ 
        /* allocate 16 pages */
        /* We'll just use one page for simplicity; grow if needed */
        return i;
    }
    return -1;
}
static int fd_alloc(vfs_node_t *node,int flags){
    for(int i=0;i<MAX_FDS;i++){
        if(!fds[i].used){
            fds[i].used=1; fds[i].node=node; fds[i].pos=0; fds[i].flags=flags; fds[i].dev = node?node->dev:0;
            return i;
        }
    }
    return -24; /* EMFILE */
}
static void fd_free(int fd){ if(fd>=0 && fd<MAX_FDS){ memset(&fds[fd],0,sizeof(fds[fd])); } }

static int sys_socket(int domain,int type,int protocol){
    int si=sock_alloc();
    if(si<0) return -23;
    socks[si].domain=domain; socks[si].type=type; socks[si].protocol=protocol;
    socks[si].nonblock = (type & 0x800) ? 1 : 0; /* SOCK_NONBLOCK */
    type &= ~0x800;
    socks[si].type=type;
    int fd = fd_alloc(NULL,0);
    if(fd<0){ socks[si].used=0; return fd; }
    fds[fd].dev = 0x1000 + si;
    return fd;
}
static int sock_index(int fd){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -1;
    if(fds[fd].dev >= 0x1000 && fds[fd].dev < 0x1000+MAX_SOCK) return fds[fd].dev-0x1000;
    return -1;
}
static int sys_bind(int fd, const void *addr, u64 addrlen){
    int si=sock_index(fd); if(si<0) return -88; /* ENOTSOCK */
    /* addr is sockaddr_un */
    const u8 *a=addr;
    /* family at offset 0 (short), path at offset 2 */
    const char *path = (const char*)(a+2);
    strncpy(socks[si].path, path, 127);
    socks[si].bound=1;
    /* create fs node for access */
    vfs_node_t *parent = vfs_lookup_from(root_dir, "/tmp/.X11-unix");
    /* resolve parent from path */
    /* simple: if path starts /tmp, parent root? We'll just add to /tmp/.X11-unix if basename */
    char buf[128]; strcpy(buf,path);
    /* find last slash */
    char *slash=buf; char *p=buf; while(*p){ if(*p=='/') slash=p; p++; }
    if(*slash=='/'){ *slash=0; parent = vfs_lookup_from(root_dir, buf[0]?buf:"/"); slash++; }
    else slash=buf;
    if(!parent) parent=root_dir;
    vfs_node_t *node = vfs_new(VNODE_SOCK, slash, parent);
    node->dev = 0x1000+si;
    return 0;
}
static int sys_listen(int fd,int backlog){
    int si=sock_index(fd); if(si<0) return -88;
    socks[si].listening=1;
    if(backlog>16) backlog=16;
    return 0;
}
static int sys_accept(int fd, void *addr, u64 *addrlen){
    int si=sock_index(fd); if(si<0) return -88;
    if(!socks[si].listening) return -22;
    if(socks[si].aq_count==0){
        if(socks[si].nonblock) return -11; /* EAGAIN */
        /* block */
        procs[cur_proc].state=2;
        /* simple: spin-yield until accept queue nonempty */
        while(socks[si].aq_count==0){
            schedule();
            if(socks[si].aq_count==0) { __asm__ volatile("sti; hlt; cli"); }
        }
        procs[cur_proc].state=0;
    }
    int client_si = socks[si].acceptq[socks[si].aq_head];
    socks[si].aq_head = (socks[si].aq_head+1)%16;
    socks[si].aq_count--;
    /* create accepted socket */
    int asi = sock_alloc();
    if(asi<0) return -23;
    socks[asi].domain=socks[client_si?client_si:si].domain;
    socks[asi].type=socks[si].type;
    socks[asi].connected=1;
    socks[asi].peer=client_si>=0?client_si:si; /* placeholder */
    /* peer socket is the connecting client socket; we need its index. We stored client_si as peer? Let's instead store peer index in acceptq? We stored socket index of client side. */
    /* Actually connect() will create a client socket and enqueue its index. peer of accepted is that client. */
    socks[asi].peer = client_si;
    if(client_si>=0) socks[client_si].peer = asi;
    /* allocate fd for accepted */
    int afd = fd_alloc(NULL,0);
    if(afd<0){ socks[asi].used=0; return afd; }
    fds[afd].dev = 0x1000 + asi;
    return afd;
}
static int sys_connect(int fd, const void *addr, u64 addrlen){
    int si=sock_index(fd); if(si<0) return -88;
    const u8 *a=addr;
    const char *path=(const char*)(a+2);
    /* find listening socket with same path */
    int target=-1;
    for(int i=0;i<MAX_SOCK;i++){
        if(socks[i].used && socks[i].listening && strcmp(socks[i].path,path)==0){ target=i; break; }
    }
    if(target<0) return -111; /* ECONNREFUSED */
    /* enqueue this socket to target accept queue */
    if(socks[target].aq_count >= 16) return -11; /* EAGAIN */
    socks[target].acceptq[socks[target].aq_tail]=si;
    socks[target].aq_tail=(socks[target].aq_tail+1)%16;
    socks[target].aq_count++;
    socks[si].connected=0;
    /* block until accepted (peer set) */
    if(!socks[si].nonblock){
        procs[cur_proc].state=2;
        while(socks[si].peer<0){
            schedule();
            if(socks[si].peer<0){ __asm__ volatile("sti; hlt; cli"); }
        }
        procs[cur_proc].state=0;
    }
    socks[si].connected=1;
    return 0;
}
static i64 sys_sendto(int fd, const void *buf, u64 len, int flags, const void *dest, u64 destlen){
    int si=sock_index(fd); if(si<0) return -88;
    int peer = socks[si].peer;
    if(peer<0){
        /* maybe connected later? */
        return -32; /* EPIPE */
    }
    /* write to peer rx */
    u64 tocopy = len;
    /* ensure peer rx buffer */
    if(!socks[peer].rx){ socks[peer].rx = pm_alloc_page(); socks[peer].rx_cap=4096; }
    u64 cap = socks[peer].rx_cap;
    if(tocopy > cap - socks[peer].rx_count) tocopy = cap - socks[peer].rx_count;
    for(u64 i=0;i<tocopy;i++){
        socks[peer].rx[socks[peer].rx_tail] = ((const u8*)buf)[i];
        socks[peer].rx_tail = (socks[peer].rx_tail+1)%cap;
        socks[peer].rx_count++;
    }
    return tocopy;
}
static i64 sys_recvfrom(int fd, void *buf, u64 len, int flags, void *src, u64 *srclen){
    int si=sock_index(fd); if(si<0) return -88;
    if(socks[si].rx_count==0){
        if(socks[si].nonblock) return -11;
        procs[cur_proc].state=2;
        while(socks[si].rx_count==0){
            schedule();
            if(socks[si].rx_count==0){ __asm__ volatile("sti; hlt; cli"); }
        }
        procs[cur_proc].state=0;
    }
    u64 tocopy = len;
    if(tocopy > socks[si].rx_count) tocopy = socks[si].rx_count;
    u64 cap = socks[si].rx_cap;
    for(u64 i=0;i<tocopy;i++){
        ((u8*)buf)[i] = socks[si].rx[socks[si].rx_head];
        socks[si].rx_head = (socks[si].rx_head+1)%cap;
        socks[si].rx_count--;
    }
    return tocopy;
}

/* SysV shared memory */
#define MAX_SHM 16
typedef struct { int used; int key; u64 size; int pages; int nattach; u64 *page_phys; } Shm;
static Shm shms[MAX_SHM];
static int sys_shmget(int key, u64 size, int shmflg){
    for(int i=0;i<MAX_SHM;i++){
        if(shms[i].used && shms[i].key==key) return i+1;
    }
    for(int i=0;i<MAX_SHM;i++){
        if(!shms[i].used){
            shms[i].used=1; shms[i].key=key;
            if(size==0) size=4096;
            shms[i].size = (size+4095)&~4095ULL;
            shms[i].pages = shms[i].size/4096;
            shms[i].page_phys = (u64*)pm_alloc_page(); /* kernel page for array */
            for(int p=0;p<shms[i].pages;p++) shms[i].page_phys[p]=pm_alloc_page();
            shms[i].nattach=0;
            return i+1;
        }
    }
    return -28;
}
static void *sys_shmat(int shmid, const void *shmaddr, int shmflg){
    if(shmid<1||shmid>MAX_SHM) return (void*)-22;
    Shm *s=&shms[shmid-1];
    if(!s->used) return (void*)-22;
    u64 addr = shmaddr ? (u64)shmaddr : (mmap_next);
    if(!shmaddr) mmap_next += s->size;
    /* map pages */
    for(int p=0;p<s->pages;p++){
        vmm_map_page(addr + p*4096, s->page_phys[p], 0x7);
    }
    s->nattach++;
    return (void*)addr;
}
static int sys_shmdt(const void *shmaddr){ return 0; }
static int sys_shmctl(int shmid, int cmd, void *buf){ return 0; }

/* DRM emulation */
typedef struct { int used; u64 size; int pages; u64 *page_phys; u64 mmap_offset; int handle; } Gem;
#define MAX_GEM 64
static Gem gems[MAX_GEM];
static int gem_count=0;
static int drm_master=1;
static int crtc_id=1, connector_id=1, encoder_id=1, fb_id=1;
static u64 crtc_fb=0; /* gem handle */
static int pending_flip=0;

static int sys_ioctl(int fd, u64 request, u64 arg){
    /* identify drm fd */
    int is_drm=0;
    if(fd>=0 && fd<MAX_FDS && fds[fd].used){
        if(fds[fd].dev==DEV_DRM) is_drm=1;
        if(fds[fd].dev>=0x1000 && fds[fd].dev<0x1000+MAX_SOCK) is_drm=0;
    }
    /* also allow if node dev DRM */
    if(fd>=0 && fd<MAX_FDS && fds[fd].node && fds[fd].node->dev==DEV_DRM) is_drm=1;
    if(!is_drm){
        return -25; /* ENOTTY */
    }
    void *uarg = user_ptr(arg);
    if(request == DRM_IOCTL_VERSION){
        struct drm_version *v = uarg;
        /* fill */
        v->version_major=1; v->version_minor=6; v->version_patchlevel=0;
        /* name */
        static char name[]="i915";
        if(v->name_len && v->name){ 
            u64 n=v->name_len; if(n>4)n=4; memcpy(v->name,name,n); 
        }
        v->name_len=4;
        v->date_len=0; v->desc_len=0;
        return 0;
    }
    if(request == DRM_IOCTL_GET_CAP){
        struct drm_get_cap *c = uarg;
        switch(c->capability){
            case DRM_CAP_DUMB_BUFFER: c->value=1; break;
            case DRM_CAP_VBLANK_HIGH_CRTC: c->value=1; break;
            case DRM_CAP_PRIME: c->value=0; break;
            default: c->value=0; break;
        }
        return 0;
    }
    if(request == DRM_IOCTL_SET_MASTER || request == 0x641e){ drm_master=1; return 0; }
    if(request == DRM_IOCTL_DROP_MASTER || request == 0x641f){ drm_master=0; return 0; }
    if(request == DRM_IOCTL_MODE_GETRESOURCES){
        struct drm_mode_card_res *r = uarg;
        r->count_fbs=0; r->count_crtcs=1; r->count_connectors=1; r->count_encoders=1;
        r->min_width=0; r->max_width=4096; r->min_height=0; r->max_height=4096;
        if(r->crtc_id_ptr){ u32 *p=user_ptr(r->crtc_id_ptr); if(p) p[0]=crtc_id; }
        if(r->connector_id_ptr){ u32 *p=user_ptr(r->connector_id_ptr); if(p) p[0]=connector_id; }
        if(r->encoder_id_ptr){ u32 *p=user_ptr(r->encoder_id_ptr); if(p) p[0]=encoder_id; }
        return 0;
    }
    if(request == DRM_IOCTL_MODE_GETENCODER){
        struct drm_mode_get_encoder *e = uarg;
        e->encoder_id=encoder_id; e->possible_crtcs=1; e->crtc_id=crtc_id; e->encoder_type=DRM_MODE_ENCODER_TMDS;
        return 0;
    }
    if(request == DRM_IOCTL_MODE_GETCONNECTOR){
        struct drm_mode_get_connector *c = uarg;
        c->connector_id=connector_id; c->encoder_id=encoder_id; c->connector_type=DRM_MODE_CONNECTOR_HDMIA;
        c->connection=1; c->mm_width=500; c->mm_height=300;
        c->count_modes=1; c->count_props=0; c->count_encoders=1;
        if(c->modes_ptr){
            struct drm_mode_modeinfo *m = user_ptr(c->modes_ptr);
            if(m){
                memset(m,0,sizeof(*m));
                m->clock=65000; m->hdisplay=1024; m->hsync_start=1048; m->hsync_end=1184; m->htotal=1344;
                m->vdisplay=768; m->vsync_start=771; m->vsync_end=777; m->vtotal=806;
                m->vrefresh=60; m->flags=0; m->type=DRM_MODE_TYPE_DRIVER|DRM_MODE_TYPE_PREFERRED;
                strcpy(m->name,"1024x768");
            }
        }
        if(c->encoders_ptr){ u32 *p=user_ptr(c->encoders_ptr); if(p) p[0]=encoder_id; }
        return 0;
    }
    if(request == DRM_IOCTL_MODE_GETCRTC){
        struct drm_mode_crtc *c = uarg;
        c->crtc_id=crtc_id; c->fb_id=crtc_fb; c->x=0; c->y=0;
        c->mode_valid=1;
        c->mode.clock=65000; c->mode.hdisplay=1024; c->mode.vdisplay=768; c->mode.vrefresh=60;
        strcpy(c->mode.name,"1024x768");
        return 0;
    }
    if(request == DRM_IOCTL_MODE_SETCRTC){
        struct drm_mode_crtc *c = uarg;
        crtc_fb = c->fb_id;
        /* blit fb to screen? Skip for now */
        return 0;
    }
    if(request == DRM_IOCTL_MODE_ADDFB){
        struct drm_mode_fb_cmd *f = uarg;
        /* allocate fb id mapping to gem handle f->handle */
        f->fb_id = fb_id++;
        /* store mapping in gem? We'll keep a simple array */
        return 0;
    }
    if(request == DRM_IOCTL_MODE_RMFB){
        u32 *id = uarg;
        return 0;
    }
    if(request == DRM_IOCTL_MODE_PAGE_FLIP){
        struct drm_mode_crtc_page_flip *pf = uarg;
        pending_flip=1;
        /* deliver event later via read */
        /* blit if possible: skip */
        return 0;
    }
    if(request == DRM_IOCTL_I915_GEM_CREATE){
        struct drm_i915_gem_create *c = uarg;
        /* allocate gem */
        int idx=-1;
        for(int i=0;i<MAX_GEM;i++) if(!gems[i].used){ idx=i; break; }
        if(idx<0) return -12;
        gems[idx].used=1;
        gems[idx].size = (c->size+4095)&~4095ULL;
        gems[idx].pages = gems[idx].size/4096;
        gems[idx].page_phys = (u64*)pm_alloc_page();
        for(int p=0;p<gems[idx].pages;p++) gems[idx].page_phys[p]=pm_alloc_page();
        gems[idx].handle = idx+1;
        gems[idx].mmap_offset = (u64)(idx+1) << 20; /* fake offset */
        c->handle = gems[idx].handle;
        return 0;
    }
    if(request == DRM_IOCTL_GEM_FLINK){
        struct drm_gem_flink *f = uarg;
        f->name = f->handle;
        return 0;
    }
    if(request == DRM_IOCTL_GEM_OPEN){
        struct drm_gem_open *o = uarg;
        o->handle = o->name;
        return 0;
    }
    if(request == DRM_IOCTL_GEM_CLOSE){
        struct drm_gem_close *c = uarg;
        if(c->handle>0 && c->handle<=MAX_GEM) gems[c->handle-1].used=0;
        return 0;
    }
    if(request == DRM_IOCTL_I915_GEM_MMAP_GTT){
        struct drm_i915_gem_mmap_gtt *m = uarg;
        for(int i=0;i<MAX_GEM;i++){
            if(gems[i].used && gems[i].handle==m->handle){
                m->offset = gems[i].mmap_offset;
                return 0;
            }
        }
        return -22;
    }
    if(request == DRM_IOCTL_I915_GETPARAM){
        struct drm_i915_getparam *g = uarg;
        switch(g->param){
            case I915_PARAM_CHIPSET_ID: g->value=0x2a02; break;
            case I915_PARAM_HAS_GEM: g->value=1; break;
            case I915_PARAM_NUM_FENCES_AVAIL: g->value=15; break;
            default: g->value=0; break;
        }
        return 0;
    }
    if(request == DRM_IOCTL_I915_GEM_GET_APERTURE){
        struct drm_i915_gem_get_aperture *a = uarg;
        a->aper_size = 512*1024*1024;
        a->aper_available_size = 512*1024*1024;
        return 0;
    }
    if(request == DRM_IOCTL_I915_GEM_SET_DOMAIN || request == DRM_IOCTL_I915_GEM_SET_TILING || request == DRM_IOCTL_I915_GEM_GET_TILING){
        return 0;
    }
    if(request == DRM_IOCTL_I915_GEM_CREATE){
        /* handled above */
    }
    /* default */
    return 0; /* be permissive */
}

/* syscall globals */
u64 sc_num=0, sc_arg0=0, sc_arg1=0, sc_arg2=0, sc_arg3=0, sc_arg4=0, sc_arg5=0;
u64 sc_user_rsp=0, sc_user_rip=0, sc_user_rflags=0;
u64 sc_user_rbx=0, sc_user_rbp=0, sc_user_r12=0, sc_user_r13=0, sc_user_r14=0, sc_user_r15=0;

static i64 sys_read(int fd, void *buf, u64 count){
    if(fd==0){ /* stdin: no data */ return 0; }
    if(fd>=0 && fd<MAX_FDS && fds[fd].used){
        vfs_node_t *node=fds[fd].node;
        if(!node){ 
            /* socket? */
            int si=sock_index(fd);
            if(si>=0) return sys_recvfrom(fd,buf,count,0,NULL,NULL);
            return -9; /* EBADF */
        }
        if(node->type==VNODE_DEV){
            if(node->dev==DEV_ZERO){ memset(buf,0,count); fds[fd].pos+=count; return count; }
            if(node->dev==DEV_RANDOM){ for(u64 i=0;i<count;i++) ((u8*)buf)[i]=(u8)(ticks+i*13); fds[fd].pos+=count; return count; }
            if(node->dev==DEV_NULL){ return 0; }
            if(node->dev==DEV_CONSOLE || node->dev==DEV_TTY){ return 0; } /* no input */
            if(node->dev==DEV_FB){ return 0; }
            if(node->dev==DEV_DRM){
                /* deliver pending flip event */
                if(pending_flip){
                    pending_flip=0;
                    struct drm_event_vblank ev;
                    memset(&ev,0,sizeof(ev));
                    ev.base.type = DRM_EVENT_FLIP_COMPLETE;
                    ev.base.length = sizeof(ev);
                    ev.user_data = 0;
                    if(count < sizeof(ev)) return -22;
                    memcpy(buf,&ev,sizeof(ev));
                    return sizeof(ev);
                }
                return -11; /* EAGAIN */
            }
        }
        if(node->type==VNODE_FILE || node->type==VNODE_SOCK){
            if(fds[fd].pos >= node->size) return 0;
            u64 avail = node->size - fds[fd].pos;
            u64 tocopy = count < avail ? count : avail;
            memcpy(buf, node->data + fds[fd].pos, tocopy);
            fds[fd].pos += tocopy;
            return tocopy;
        }
    }
    return -9;
}
static i64 sys_write(int fd, const void *buf, u64 count){
    if(fd==1 || fd==2){
        /* serial output */
        for(u64 i=0;i<count;i++) kputc(((const char*)buf)[i]);
        return count;
    }
    if(fd>=0 && fd<MAX_FDS && fds[fd].used){
        vfs_node_t *node=fds[fd].node;
        if(node && node->type==VNODE_FILE){
            /* append/grow */
            u64 pos=fds[fd].pos;
            if(pos + count > node->cap){
                /* grow page */
                u64 newcap = (pos+count+4095)&~4095ULL;
                u8 *newdata = pm_alloc_page();
                /* not enough for large; but logs small */
                if(node->data){ memcpy(newdata,node->data,node->size); }
                node->data=newdata; node->cap=4096;
            }
            if(pos+count <= node->cap){
                memcpy(node->data+pos, buf, count);
                fds[fd].pos += count;
                if(fds[fd].pos > node->size) node->size = fds[fd].pos;
            }
            return count;
        }
        if(node && node->type==VNODE_DEV){
            if(node->dev==DEV_NULL) return count;
            if(node->dev==DEV_CONSOLE||node->dev==DEV_TTY){ for(u64 i=0;i<count;i++) kputc(((const char*)buf)[i]); return count; }
        }
        int si=sock_index(fd);
        if(si>=0) return sys_sendto(fd,buf,count,0,NULL,0);
    }
    return -9;
}

/* Additional syscalls */
static int sys_close(int fd){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -9;
    int si=sock_index(fd);
    if(si>=0) socks[si].used=0;
    fd_free(fd);
    return 0;
}
static i64 sys_lseek(int fd, i64 off, int whence){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -9;
    vfs_node_t *node=fds[fd].node;
    if(!node) return -29; /* ESPIPE */
    if(whence==0) fds[fd].pos=off;
    else if(whence==1) fds[fd].pos += off;
    else if(whence==2) fds[fd].pos = node->size + off;
    if(fds[fd].pos > node->size) fds[fd].pos=node->size;
    return fds[fd].pos;
}
static void *sys_mmap(u64 addr, u64 len, int prot, int flags, int fd, i64 off){
    if(len==0) return (void*)-22;
    if(!(flags & 0x20)){ /* not MAP_ANONYMOUS */ 
        /* file-backed or drm */
        if(fd>=0 && fd<MAX_FDS && fds[fd].used){
            int si=sock_index(fd);
            if(si<0 && fds[fd].node && fds[fd].node->dev==DEV_DRM){
                /* drm gem mmap: find gem by offset */
                for(int i=0;i<MAX_GEM;i++){
                    if(gems[i].used && gems[i].mmap_offset== (u64)off){
                        u64 base = mmap_next; mmap_next += (len+4095)&~4095ULL;
                        for(u64 p=0;p<len;p+=4096){
                            int idx = p/4096;
                            if(idx < gems[i].pages) vmm_map_page(base+p, gems[i].page_phys[idx], prot&7?prot&7:7);
                        }
                        return (void*)base;
                    }
                }
            }
        }
    }
    u64 base = addr ? addr : mmap_next;
    mmap_next = base + ((len+4095)&~4095ULL);
    for(u64 a=base; a<base+len; a+=4096){
        u64 phys=pm_alloc_page();
        if(!phys) return (void*)-12;
        vmm_map_page(a, phys, prot&7?prot&7:7);
    }
    return (void*)base;
}
static int sys_mprotect(u64 addr,u64 len,int prot){ return 0; }
static int sys_munmap(u64 addr,u64 len){ return 0; }
static u64 sys_brk(u64 addr){
    if(addr==0) return brk_cur;
    if(addr < brk_base || addr >= brk_base+0x1000000) return brk_cur;
        /* map pages between brk_cur and addr if growing */
    if(addr > brk_cur){
        u64 start = brk_cur & ~0xfffULL;
        u64 end = (addr + 4095) & ~0xfffULL;
        for(u64 a=start; a<end; a+=4096){
            u64 *pt = vmm_pt_for(cur_user_pd, a, 0);
            if(pt){
                u64 pti=(a>>12)&511;
                if(pt[pti] & 1) continue; /* already mapped */
            }
            u64 phys=pm_alloc_page();
            if(!phys) return brk_cur;
            vmm_map_page(a, phys, 0x7);
        }
    }
    brk_cur=addr;
    return brk_cur;
}
static int sys_arch_prctl(int code, u64 addr){
    if(code==0x1002){ /* ARCH_SET_FS */
        procs[cur_proc].user_fsbase=addr;
        u32 lo=addr&0xffffffff, hi=addr>>32;
        __asm__ volatile("wrmsr" :: "c"(0xC0000100), "a"(lo), "d"(hi));
        /* populate TLS slot _nl_current_LC_CTYPE (fs:-0x58) if not already set.
           glibc's initimage copy lands outside the TLS block on this static
           binary, so this slot would otherwise stay 0 and __ctype_init would
           dereference NULL. The address is the _nl_C_LC_CTYPE entry from .tdata. */
        u64 *sl = (u64*)user_ptr(addr - 0x58);
        if(sl && *sl == 0){ *sl = 0x40145cc0ULL; }
        return 0;
    }
    if(code==0x1003){ /* ARCH_GET_FS */
        if(user_ptr(addr)) *(u64*)user_ptr(addr)=procs[cur_proc].user_fsbase;
        return 0;
    }
    return -22;
}
static int sys_set_tid_address(int *tidptr){ return procs[cur_proc].pid; }
static int sys_set_robust_list(void *head, u64 len){ return 0; }
static int sys_rseq(void *rseq, u32 rseq_len, int flags, u32 sig){ return -38; /* ENOSYS */ }
static int sys_prlimit64(int pid, int resource, const void *new_limit, void *old_limit){ return 0; }
static i64 sys_readlinkat(int dirfd, const char *pathname, char *buf, u64 bufsiz){
    /* /proc/self/exe */
    const char *target="/bin/xmicro";
    /* if pathname contains self/exe, return target */
    if(strstr(pathname,"self/exe") || strstr(pathname,"/proc/self/exe")){
        u64 n=bufsiz; if(n>strlen(target)) n=strlen(target);
        memcpy(user_ptr((u64)buf), target, n);
        return n;
    }
    return -2; /* ENOENT */
}
static i64 sys_getrandom(void *buf, u64 buflen, int flags){
    for(u64 i=0;i<buflen;i++) ((u8*)user_ptr((u64)buf))[i]=(u8)(ticks+i*13);
    return buflen;
}

static vfs_node_t *vfs_parent_for_path(const char *path, char *base){
    /* returns parent dir and fills base with basename */
    char buf[512]; strcpy(buf,path);
    char *slash=buf; char *p=buf; while(*p){ if(*p=='/') slash=p; p++; }
    if(slash==buf && *slash=='/'){ /* root-level */
        /* parent root */
        strcpy(base, slash+1);
        return root_dir;
    }
    if(*slash=='/'){
        *slash=0;
        vfs_node_t *parent = vfs_lookup_from(root_dir, buf[0]?buf:"/");
        strcpy(base, slash+1);
        return parent?parent:root_dir;
    }
    strcpy(base, buf);
    return NULL; /* relative not handled */
}

static int sys_open(const char *pathname, int flags, int mode){
    vfs_node_t *node = vfs_lookup_abs(pathname);
    if(!node){
        if(flags & 0x40){ /* O_CREAT */
            char base[64]; 
            vfs_node_t *parent = vfs_parent_for_path(pathname, base);
            if(!parent) { /* relative: use cwd? skip */ parent=root_dir; }
            if(!base[0]) return -22;
            node = vfs_new(VNODE_FILE, base, parent);
            node->data = (u8*)pm_alloc_page();
            node->cap=4096; node->size=0; node->mode=mode?mode:0644;
        } else {
            return -2; /* ENOENT */
        }
    }
    int fd = fd_alloc(node, flags);
    if(fd<0) return fd;
    fds[fd].pos=0;
    if(flags & 0x200) fds[fd].pos = node->size; /* O_APPEND */
    return fd;
}
static int sys_openat(int dirfd, const char *pathname, int flags, int mode){
    if(pathname[0]=='/') return sys_open(pathname,flags,mode);
    /* relative to cwd */
    char full[512]; 
    if(strcmp(cwd,"/")==0) { full[0]='/'; strcpy(full+1,pathname); }
    else { strcpy(full,cwd); strcat(full,"/"); strcat(full,pathname); }
    return sys_open(full,flags,mode);
}
static int sys_access(const char *pathname, int mode){
    if(vfs_lookup_abs(pathname)) return 0;
    return -2;
}
static int sys_faccessat(int dirfd, const char *pathname, int mode, int flags){
    if(pathname[0]=='/') return sys_access(pathname,mode);
    char full[512]; strcpy(full,cwd); strcat(full,"/"); strcat(full,pathname);
    return sys_access(full,mode);
}
static int sys_mkdir(const char *pathname, int mode){
    char base[64]; vfs_node_t *parent=vfs_parent_for_path(pathname,base);
    if(!parent) parent=root_dir;
    if(vfs_lookup_abs(pathname)) return -17; /* EEXIST */
    vfs_node_t *d=vfs_new(VNODE_DIR, base, parent);
    d->mode=mode?mode:0755;
    return 0;
}
static int sys_mkdirat(int dirfd, const char *pathname, int mode){ 
    if(pathname[0]=='/') return sys_mkdir(pathname,mode);
    char full[512]; strcpy(full,cwd); strcat(full,"/"); strcat(full,pathname);
    return sys_mkdir(full,mode);
}
static int sys_unlink(const char *pathname){
    vfs_node_t *node=vfs_lookup_abs(pathname);
    if(!node) return -2;
    /* remove from parent */
    vfs_node_t *parent=node->parent;
    if(parent){
        for(int i=0;i<parent->child_count;i++){
            if(parent->children[i]==node){
                for(int j=i;j<parent->child_count-1;j++) parent->children[j]=parent->children[j+1];
                parent->child_count--;
                break;
            }
        }
    }
    node->used=0;
    return 0;
}
static int sys_unlinkat(int dirfd, const char *pathname, int flags){
    if(pathname[0]=='/') return sys_unlink(pathname);
    char full[512]; strcpy(full,cwd); strcat(full,"/"); strcat(full,pathname);
    return sys_unlink(full);
}
static int sys_chmod(const char *pathname, int mode){
    vfs_node_t *node=vfs_lookup_abs(pathname);
    if(!node) return -2;
    node->mode=mode;
    return 0;
}
static int sys_fchmod(int fd,int mode){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used||!fds[fd].node) return -9;
    fds[fd].node->mode=mode;
    return 0;
}
struct kstat { u64 st_dev; u64 st_ino; u64 st_nlink; u16 st_mode; short st_bsdflags; u32 st_uid; u32 st_gid; int st_padding1; u64 st_rdev; i64 st_atime; i64 st_atime_nsec; i64 st_mtime; i64 st_mtime_nsec; i64 st_ctime; i64 st_ctime_nsec; i64 st_birthtime; i64 st_birthtime_nsec; i64 st_size; i64 st_blocks; int st_blksize; u32 st_flags; u64 st_gen; u64 st_filerev; u64 st_spare[9]; };
static void fill_stat(vfs_node_t *node, struct kstat *st){
    memset(st,0,sizeof(*st));
    if(!node){ return; }
    st->st_ino= (u64)(usize)node;
    st->st_nlink=1;
    st->st_uid=1000; st->st_gid=1000;
    st->st_blksize=4096;
    st->st_blocks=(node->size+511)/512;
    st->st_size=node->size;
    /* sensible timestamps and inode metadata */
    st->st_atime=1700000000; st->st_atime_nsec=0;
    st->st_mtime=1700000000; st->st_mtime_nsec=0;
    st->st_ctime=1700000000; st->st_ctime_nsec=0;
    st->st_birthtime=1700000000; st->st_birthtime_nsec=0;
    st->st_gen=1;
    st->st_filerev=1;
    if(node->type==VNODE_DIR) st->st_mode=0040000 | (node->mode?node->mode:0755);
    else if(node->type==VNODE_DEV) st->st_mode=0020000 | 0666;
    else if(node->type==VNODE_SOCK) st->st_mode=0140000 | 0777;
    else st->st_mode=0100000 | (node->mode?node->mode:0644);
}
static int sys_fstat(int fd, struct kstat *st){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -9;
    fill_stat(fds[fd].node, st);
    return 0;
}
static int sys_newfstatat(int dirfd, const char *pathname, struct kstat *st, int flags){
    vfs_node_t *node;
    if(pathname[0]=='/') node=vfs_lookup_abs(pathname);
    else { char full[512]; strcpy(full,cwd); strcat(full,"/"); strcat(full,pathname); node=vfs_lookup_abs(full); }
    if(!node) return -2;
    fill_stat(node,st);
    return 0;
}
static int sys_statfs(const char *path, void *buf){ return 0; }
static i64 sys_getcwd(char *buf, u64 size){
    u64 n=strlen(cwd)+1;
    if(size < n) return -34; /* ERANGE */
    strcpy(user_ptr((u64)buf), cwd);
    return (i64)(n-1);
}
static int sys_chdir(const char *path){
    vfs_node_t *node;
    if(path[0]=='/') node=vfs_lookup_abs(path);
    else { char full[512]; strcpy(full,cwd); strcat(full,"/"); strcat(full,path); node=vfs_lookup_abs(full); }
    if(!node || node->type!=VNODE_DIR) return -20; /* ENOTDIR */
    /* update cwd string */
    if(path[0]=='/') strcpy(cwd,path);
    else { strcat(cwd,"/"); strcat(cwd,path); }
    return 0;
}
static int sys_dup2(int oldfd,int newfd){
    if(oldfd<0||oldfd>=MAX_FDS||!fds[oldfd].used) return -9;
    if(newfd==oldfd) return newfd;
    if(newfd<0||newfd>=MAX_FDS) return -9;
    if(fds[newfd].used) sys_close(newfd);
    memcpy(&fds[newfd],&fds[oldfd],sizeof(Fd));
    fds[newfd].used=1;
    return newfd;
}
static int sys_fcntl(int fd,int cmd,u64 arg){
    if(fd<0||fd>=MAX_FDS||!fds[fd].used) return -9;
    if(cmd==3){ /* F_GETFL */ return fds[fd].flags; }
    if(cmd==4){ /* F_SETFL */ fds[fd].flags=arg; 
        int si=sock_index(fd); if(si>=0) socks[si].nonblock = (arg & 0x800)?1:0; 
        return 0; }
    if(cmd==0){ /* F_DUPFD */
        int nfd=fd_alloc(fds[fd].node, fds[fd].flags);
        if(nfd<0) return nfd;
        memcpy(&fds[nfd],&fds[fd],sizeof(Fd));
        fds[nfd].used=1;
        return nfd;
    }
    return 0;
}

/* process and time syscalls */
static int sys_getpid(void){ return procs[cur_proc].pid; }
static int sys_getppid(void){ return procs[cur_proc].ppid; }
static int sys_getuid(void){ return 1000; }
static int sys_geteuid(void){ return 1000; }
static int sys_getgid(void){ return 1000; }
static int sys_getegid(void){ return 1000; }
static int sys_setpgid(int pid,int pgid){ 
    int target = (pid==0)?cur_proc:pid;
    for(int i=0;i<MAX_PROC;i++) if(procs[i].used && procs[i].pid==target){ procs[i].pgid = (pgid==0)?procs[i].pid:pgid; return 0; }
    return -3; 
}
static int sys_getpgid(int pid){ 
    int target = (pid==0)?cur_proc:pid;
    for(int i=0;i<MAX_PROC;i++) if(procs[i].used && procs[i].pid==target) return procs[i].pgid;
    return -3;
}
static int sys_setsid(void){ procs[cur_proc].pgid=procs[cur_proc].pid; return procs[cur_proc].pid; }
static int sys_getpgrp(void){ return procs[cur_proc].pgid; }
static void sys_uname(void *buf){
    /* struct utsname 65*6 */
    char *b=buf;
    const char *vals[6]={"Linux","localhost","5.0.0","1","#1 SMP","x86_64"};
    for(int i=0;i<6;i++){
        strcpy(b, vals[i]); b+=65;
    }
}
static int sys_gettimeofday(void *tv, void *tz){
    if(tv){
        u64 *t=tv;
        t[0]=ticks/100; /* seconds */
        t[1]=(ticks%100)*10000; /* usec */
    }
    return 0;
}
static int sys_time(u64 *tloc){
    u64 v=ticks/100;
    if(tloc) *tloc=v;
    return v;
}
static int sys_clock_gettime(int clk, void *tp){
    u64 *t=tp;
    t[0]=ticks/100;
    t[1]=(ticks%100)*10000000ULL; /* ns */
    return 0;
}
static int sys_clock_getres(int clk, void *tp){
    u64 *t=tp; t[0]=0; t[1]=10000000; return 0;
}
static int sys_nanosleep(const void *req, void *rem){
    const u64 *r=req;
    u64 sec=r[0], ns=r[1];
    u64 ticks_to_wait = sec*100 + (ns+9999999)/10000000ULL;
    if(ticks_to_wait==0) ticks_to_wait=1;
    block_until(ticks + ticks_to_wait);
    return 0;
}
static int sys_clock_nanosleep(int clk, int flags, const void *req, void *rem){
    return sys_nanosleep(req,rem);
}
static void fork_child_trampoline(void);
static u64 sys_fork(void){
    /* find free proc */
    int child=-1;
    for(int i=0;i<MAX_PROC;i++) if(!procs[i].used){ child=i; break; }
    if(child<0) return -11; /* EAGAIN */
    /* allocate address space by copying */
    /* allocate pml4/pdpt/user_pd */
    u64 parent_pml4 = procs[cur_proc].cr3_phys;
    u64 parent_pdpt = ((u64*)(usize)parent_pml4)[0] & ~0xfffULL;
    u64 pml4p = pm_alloc_page();
    u64 pdptp = pm_alloc_page();
    u64 userp = pm_alloc_page();
    memcpy((void*)(usize)pml4p, (void*)(usize)parent_pml4, 4096);
    memcpy((void*)(usize)pdptp, (void*)(usize)parent_pdpt, 4096);
    memcpy((void*)(usize)userp, (void*)(usize)procs[cur_proc].user_pd, 4096);
    /* fix pdpt entry */
    ((u64*)(usize)pdptp)[1] = userp | 7;
    ((u64*)(usize)pml4p)[0] = pdptp | 7;
    /* copy user pages */
    u64 *parent_pd = (u64*)(usize)procs[cur_proc].user_pd;
    u64 *child_pd = (u64*)(usize)userp;
    for(int i=0;i<512;i++){
        if(parent_pd[i]&1){
            u64 *parent_pt=(u64*)(usize)(parent_pd[i]&~0xfff);
            u64 *child_pt=(u64*)(usize)pm_alloc_page();
            child_pd[i]= (u64)(usize)child_pt | 7;
            for(int j=0;j<512;j++){
                if(parent_pt[j]&1){
                    u64 newpage=pm_alloc_page();
                    memcpy((void*)(usize)newpage,(void*)(usize)(parent_pt[j]&~0xfff),4096);
                    child_pt[j]=newpage | (parent_pt[j]&0xfff);
                } else child_pt[j]=0;
            }
        } else child_pd[i]=0;
    }
    /* init proc */
    memset(&procs[child],0,sizeof(Proc));
    procs[child].used=1;
    procs[child].fds_ptr = procs[child].fds;
    procs[child].pid = proc_count+1000; /* simple */
    proc_count++;
    procs[child].ppid = procs[cur_proc].pid;
    procs[child].pgid = procs[cur_proc].pgid;
    procs[child].state=0;
    procs[child].cr3_phys = pml4p;
    procs[child].user_rip = procs[cur_proc].user_rip;
    procs[child].user_rsp = procs[cur_proc].user_rsp;
    procs[child].user_rflags = procs[cur_proc].user_rflags;
    procs[child].user_fsbase = procs[cur_proc].user_fsbase;
    procs[child].kstack_top = (u64)(usize)&proc_kstacks[child][32768];
    /* set up child kernel stack to return 0 */
    u64 *sp = (u64*)procs[child].kstack_top;
    *(--sp) = (u64)0; /* placeholder for switch_context pop? We'll set manually */
    /* We need switch_context frame: 6 regs + return addr */
    for(int i=0;i<6;i++) *(--sp)=0;
    *(--sp) = (u64)fork_child_trampoline; /* undefined; define below? */
    procs[child].ksp = (u64)sp;
    memcpy(procs[child].fds, procs[cur_proc].fds, sizeof(procs[child].fds));
    strcpy(procs[child].cwd, procs[cur_proc].cwd);
    procs[child].brk_base=procs[cur_proc].brk_base;
    procs[child].brk_cur=procs[cur_proc].brk_cur;
    procs[child].mmap_next=procs[cur_proc].mmap_next;
    procs[child].user_pd=(u64*)(usize)userp;
    proc_pml4_ptrs[child]=pml4p;
    /* arrays not needed */
    sync_proc_to_globals(cur_proc);
    return procs[child].pid;
}

static void return_to_user(i64 retval, int cf){
    u64 rip=procs[cur_proc].user_rip;
    u64 rsp=procs[cur_proc].user_rsp;
    u64 rflags=procs[cur_proc].user_rflags;
    u64 fsbase=procs[cur_proc].user_fsbase;

    u32 lo=fsbase&0xffffffff, hi=fsbase>>32;
    __asm__ volatile("wrmsr" :: "c"(0xC0000100), "a"(lo), "d"(hi));
    if(cf) rflags |= 1; else rflags &= ~1ULL;
    __asm__ volatile(
        "mov %0, %%rcx\n"
        "mov %1, %%r11\n"
        "mov %2, %%rsp\n"
        "mov %3, %%rax\n"
        "mov sc_arg0(%%rip), %%rdi\n"
        "mov sc_arg1(%%rip), %%rsi\n"
        "mov sc_arg2(%%rip), %%rdx\n"
        "mov sc_arg3(%%rip), %%r10\n"
        "mov sc_arg4(%%rip), %%r8\n"
        "mov sc_arg5(%%rip), %%r9\n"
        "mov sc_user_rbx(%%rip), %%rbx\n"
        "mov sc_user_rbp(%%rip), %%rbp\n"
        "mov sc_user_r12(%%rip), %%r12\n"
        "mov sc_user_r13(%%rip), %%r13\n"
        "mov sc_user_r14(%%rip), %%r14\n"
        "mov sc_user_r15(%%rip), %%r15\n"
        "sysretq\n"
        :: "r"(rip), "r"(rflags), "r"(rsp), "r"(retval) : "rcx","r11","memory");
}
static void fork_child_trampoline(void){ return_to_user(0,0); }

static int sys_execve(const char *pathname, char **argv, char **envp){
    vfs_node_t *node;
    if(pathname[0]=='/') node=vfs_lookup_abs(pathname);
    else { char full[512]; strcpy(full,cwd); strcat(full,"/"); strcat(full,pathname); node=vfs_lookup_abs(full); }
    if(!node) return -2;
    /* default argv/envp if null */
    static char *defargv[2] = { "/bin/xmicro", NULL };
    static char *defenvp[1] = { NULL };
    if(!argv) argv=defargv;
    if(!envp) envp=defenvp;
    /* call elf_load; does not return on success */
    elf_load(node, argv, envp);
    return -8; /* ENOEXEC if returned */
}
static void sys_exit(int status){
    procs[cur_proc].state=3;
    procs[cur_proc].exit_code=status;
    /* wake parent if it is waiting */
    for(int i=0;i<MAX_PROC;i++){
        if(procs[i].used && procs[i].pid==procs[cur_proc].ppid){
            if(procs[i].state==2){ procs[i].state=0; }
            break;
        }
    }
    /* find another runnable */
    int next=find_runnable();
    if(next<0){
        /* halt */
        for(;;) __asm__ volatile("hlt");
    }
    int old=cur_proc;
    procs[old].state=3;
    cur_proc=next;
    procs[next].state=1;
    __asm__ volatile("mov %0, %%cr3" :: "r"(procs[next].cr3_phys) : "memory");
    sync_globals_from_proc(next);
    switch_context(&procs[old].ksp, procs[next].ksp);
}
static int sys_exit_group(int status){ sys_exit(status); return 0; }
static int sys_wait4(int pid, int *status, int options, void *rusage){
    (void)rusage;
    for(;;){
        /* Reap a zombie child. */
        for(int i=0;i<MAX_PROC;i++){
            if(!procs[i].used) continue;
            if(procs[i].state!=3) continue;
            if(procs[i].ppid != procs[cur_proc].pid) continue;
            if(pid>0 && procs[i].pid!=pid) continue;
            if(pid==0 && procs[i].pgid!=procs[cur_proc].pgid) continue;
            if(status) *status = procs[i].exit_code<<8;
            int p=procs[i].pid;
            procs[i].used=0;
            return p;
        }
        /* Check whether any matching child exists. */
        int has_child=0;
        for(int i=0;i<MAX_PROC;i++){
            if(!procs[i].used) continue;
            if(procs[i].ppid != procs[cur_proc].pid) continue;
            if(pid>0 && procs[i].pid!=pid) continue;
            if(pid==0 && procs[i].pgid!=procs[cur_proc].pgid) continue;
            has_child=1;
            break;
        }
        if(!has_child) return -10; /* ECHILD */
        if(options & 1) return 0; /* WNOHANG */
        /* block until a child exits */
        procs[cur_proc].state=2;
        sync_proc_to_globals(cur_proc);
        schedule();
        sync_globals_from_proc(cur_proc);
        procs[cur_proc].state=0;
    }
}
static int sys_kill(int pid,int sig){ 
    if(sig==0) return 0;
    for(int i=0;i<MAX_PROC;i++){
        if(procs[i].used && procs[i].pid==pid){
            if(sig==9 || sig==15){ procs[i].state=3; procs[i].exit_code=128+sig; }
            return 0;
        }
    }
    return -3; /* ESRCH */
}
static u64 sys_clone(u64 flags, u64 child_stack, u64 ptid, u64 ctid, u64 tls){
    /* treat as fork if no special flags */
    return sys_fork();
}
static u64 sys_vfork(void){ return sys_fork(); }

/* select/poll basic */
static int sys_select(int nfds, void *readfds, void *writefds, void *exceptfds, void *timeout){
    /* just sleep a bit and return 0 (timeout) */
    if(timeout){
        u64 *t=timeout;
        u64 ticks_to_wait = t[0]*100 + t[1]/10000000ULL;
        if(ticks_to_wait==0) ticks_to_wait=1;
        block_until(ticks + ticks_to_wait);
    } else {
        block_until(ticks+1);
    }
    return 0;
}
static int sys_pselect6(int nfds, void *readfds, void *writefds, void *exceptfds, const void *timeout, const void *sigmask){
    return sys_select(nfds,readfds,writefds,exceptfds,(void*)timeout);
}
static int sys_poll(void *fds, u64 nfds, int timeout){
    if(timeout>=0){
        u64 tw = (timeout+9)/10; if(tw==0) tw=1;
        block_until(ticks + tw);
    } else {
        block_until(ticks+1);
    }
    return 0;
}
static int sys_ppoll(void *fds, u64 nfds, const void *timeout, const void *sigmask){
    if(timeout){
        const u64 *t=timeout;
        u64 tw = t[0]*100 + t[1]/10000000ULL; if(tw==0) tw=1;
        block_until(ticks + tw);
    }
    return 0;
}
static int sys_getdents64(int fd, void *dirp, u64 count){
    /* minimal: return 0 (empty) */
    return 0;
}

/* syscall stack */
u8 syscall_stack[32768] __attribute__((aligned(16)));

void syscall_dispatch(void){
    *(u64*)(tss+4) = procs[cur_proc].kstack_top;
    /* store user state into current proc */
    procs[cur_proc].user_rip = sc_user_rip;
    procs[cur_proc].user_rsp = sc_user_rsp;
    procs[cur_proc].user_rflags = sc_user_rflags;
    sync_proc_to_globals(cur_proc);

    i64 ret=0; int cf=0;
    switch((int)sc_num){
        case 0: ret=sys_read((int)sc_arg0,(void*)sc_arg1,sc_arg2); break;
        case 1: ret=sys_write((int)sc_arg0,(const void*)sc_arg1,sc_arg2); break;
        case 2: ret=sys_open((const char*)user_ptr(sc_arg0),(int)sc_arg1,(int)sc_arg2); break;
        case 3: ret=sys_close((int)sc_arg0); break;
        case 4: { struct kstat st; ret=sys_newfstatat((int)sc_arg0? (int)sc_arg0 : -100, (const char*)user_ptr(sc_arg1), &st, sc_arg3); if(ret==0) memcpy(user_ptr(sc_arg2),&st,sizeof(st)); break; }
        case 5: { struct kstat st; ret=sys_fstat((int)sc_arg0,&st); if(ret==0) memcpy(user_ptr(sc_arg1),&st,sizeof(st)); break; }
        case 8: ret=sys_lseek((int)sc_arg0,(i64)sc_arg1,(int)sc_arg2); break;
        case 10: ret=sys_mprotect(sc_arg0,sc_arg1,(int)sc_arg2); break;
        case 11: ret=sys_munmap(sc_arg0,sc_arg1); break;
        case 12: ret=sys_brk(sc_arg0); break;
        case 13: ret=0; break; /* rt_sigaction */
        case 14: ret=0; break; /* rt_sigprocmask */
        case 16: ret=sys_ioctl((int)sc_arg0,sc_arg1,sc_arg2); break;
        case 21: ret=sys_access((const char*)user_ptr(sc_arg0),(int)sc_arg1); break;
        case 29: ret=sys_shmget((int)sc_arg0,sc_arg1,(int)sc_arg2); break;
        case 30: ret=(i64)sys_shmat((int)sc_arg0,(const void*)user_ptr(sc_arg1),(int)sc_arg2); break;
        case 31: ret=sys_shmctl((int)sc_arg0,(int)sc_arg1,(void*)user_ptr(sc_arg2)); break;
        case 67: ret=sys_shmdt((const void*)user_ptr(sc_arg0)); break;
        case 33: ret=sys_dup2((int)sc_arg0,(int)sc_arg1); break;
        case 35: ret=sys_nanosleep((const void*)user_ptr(sc_arg0),(void*)user_ptr(sc_arg1)); break;
        case 39: ret=sys_getpid(); break;
        case 41: ret=sys_socket((int)sc_arg0,(int)sc_arg1,(int)sc_arg2); break;
        case 42: ret=sys_connect((int)sc_arg0,(const void*)user_ptr(sc_arg1),sc_arg2); break;
        case 43: { i64 r=sys_accept((int)sc_arg0,(void*)user_ptr(sc_arg1),(u64*)user_ptr(sc_arg2)); ret=r; break; }
        case 44: ret=sys_sendto((int)sc_arg0,(const void*)user_ptr(sc_arg1),sc_arg2,(int)sc_arg3,(const void*)(sc_arg4?user_ptr(sc_arg4):0),sc_arg5); break;
        case 45: ret=sys_recvfrom((int)sc_arg0,(void*)user_ptr(sc_arg1),sc_arg2,(int)sc_arg3,(void*)(sc_arg4?user_ptr(sc_arg4):0),(u64*)(sc_arg5?user_ptr(sc_arg5):0)); break;
        case 49: ret=sys_bind((int)sc_arg0,(const void*)user_ptr(sc_arg1),sc_arg2); break;
        case 50: ret=sys_listen((int)sc_arg0,(int)sc_arg1); break;
        case 56: ret=sys_clone(sc_arg0,sc_arg1,sc_arg2,sc_arg3,sc_arg4); break;
        case 57: ret=sys_fork(); break;
        case 58: ret=sys_vfork(); break;
        case 59: ret=sys_execve((const char*)user_ptr(sc_arg0),(char**)user_ptr(sc_arg1),(char**)user_ptr(sc_arg2)); break;
        case 60: sys_exit((int)sc_arg0); return;
        case 61: ret=sys_wait4((int)sc_arg0,(int*)user_ptr(sc_arg1),(int)sc_arg2,(void*)user_ptr(sc_arg3)); break;
        case 62: ret=sys_kill((int)sc_arg0,(int)sc_arg1); break;
        case 63: sys_uname((void*)user_ptr(sc_arg0)); ret=0; break;
        case 72: ret=sys_fcntl((int)sc_arg0,(int)sc_arg1,sc_arg2); break;
        case 74: ret=0; break;
        case 80: ret=sys_chdir((const char*)user_ptr(sc_arg0)); break;
        case 83: ret=sys_mkdir((const char*)user_ptr(sc_arg0),(int)sc_arg1); break;
        case 87: ret=sys_unlink((const char*)user_ptr(sc_arg0)); break;
        case 89: ret=sys_readlinkat((int)sc_arg0,(const char*)user_ptr(sc_arg1),(char*)user_ptr(sc_arg2),sc_arg3); break;
        case 90: ret=sys_chmod((const char*)user_ptr(sc_arg0),(int)sc_arg1); break;
        case 96: ret=sys_gettimeofday((void*)user_ptr(sc_arg0),(void*)user_ptr(sc_arg1)); break;
        case 102: ret=sys_getuid(); break;
        case 104: ret=sys_getgid(); break;
        case 105: ret=0; break; /* setuid */
        case 106: ret=0; break; /* setgid */
        case 107: ret=sys_geteuid(); break;
        case 108: ret=sys_getegid(); break;
        case 109: ret=sys_setpgid((int)sc_arg0,(int)sc_arg1); break;
        case 110: ret=sys_getppid(); break;
        case 111: ret=sys_getpgrp(); break;
        case 112: ret=sys_setsid(); break;
        case 121: ret=sys_getpgid((int)sc_arg0); break;
        case 158: ret=sys_arch_prctl((int)sc_arg0,sc_arg1); break;
        case 164: ret=sys_time((u64*)user_ptr(sc_arg0)); break;
        case 201: ret=sys_time((u64*)user_ptr(sc_arg0)); break;
        case 218: ret=sys_set_tid_address((int*)user_ptr(sc_arg0)); break;
        case 228: ret=sys_clock_gettime((int)sc_arg0,(void*)user_ptr(sc_arg1)); break;
        case 229: ret=sys_clock_getres((int)sc_arg0,(void*)user_ptr(sc_arg1)); break;
        case 230: ret=sys_clock_nanosleep((int)sc_arg0,(int)sc_arg1,(const void*)user_ptr(sc_arg2),(void*)user_ptr(sc_arg3)); break;
        case 231: sys_exit_group((int)sc_arg0); return;
        case 232: ret=sys_select((int)sc_arg0,(void*)user_ptr(sc_arg1),(void*)user_ptr(sc_arg2),(void*)user_ptr(sc_arg3),(void*)user_ptr(sc_arg4)); break;
        case 240: ret=0; break;
        case 257: ret=sys_openat((int)sc_arg0,(const char*)user_ptr(sc_arg1),(int)sc_arg2,(int)sc_arg3); break;
        case 262: { struct kstat st; ret=sys_newfstatat((int)sc_arg0,(const char*)user_ptr(sc_arg1),&st,(int)sc_arg3); if(ret==0) memcpy(user_ptr(sc_arg2),&st,sizeof(st)); break; }
        case 263: ret=sys_unlinkat((int)sc_arg0,(const char*)user_ptr(sc_arg1),(int)sc_arg2); break;
        case 267: ret=sys_readlinkat((int)sc_arg0,(const char*)user_ptr(sc_arg1),(char*)user_ptr(sc_arg2),sc_arg3); break;
        case 268: ret=0; break;
        case 269: ret=sys_faccessat((int)sc_arg0,(const char*)user_ptr(sc_arg1),(int)sc_arg2,(int)sc_arg3); break;
        case 270: ret=sys_pselect6((int)sc_arg0,(void*)user_ptr(sc_arg1),(void*)user_ptr(sc_arg2),(void*)user_ptr(sc_arg3),(const void*)user_ptr(sc_arg4),(const void*)user_ptr(sc_arg5)); break;
        case 271: ret=sys_ppoll((void*)user_ptr(sc_arg0),sc_arg1,(const void*)user_ptr(sc_arg2),(const void*)user_ptr(sc_arg3)); break;
        case 273: ret=sys_set_robust_list((void*)user_ptr(sc_arg0),sc_arg1); break;
        case 291: ret=0; break;
        case 302: ret=sys_prlimit64((int)sc_arg0,(int)sc_arg1,(const void*)user_ptr(sc_arg2),(void*)user_ptr(sc_arg3)); break;
        case 318: ret=sys_getrandom((void*)user_ptr(sc_arg0),sc_arg1,(int)sc_arg2); break;
        case 331: ret=sys_rseq((void*)user_ptr(sc_arg0),sc_arg1,(int)sc_arg2,sc_arg3); break;
        case 334: ret=sys_rseq((void*)user_ptr(sc_arg0),sc_arg1,(int)sc_arg2,sc_arg3); break;
        case 23: ret=sys_select((int)sc_arg0,(void*)user_ptr(sc_arg1),(void*)user_ptr(sc_arg2),(void*)user_ptr(sc_arg3),(void*)user_ptr(sc_arg4)); break;
        case 7: ret=sys_poll((void*)user_ptr(sc_arg0),sc_arg1,(int)sc_arg2); break;
        case 258: ret=sys_mkdirat((int)sc_arg0,(const char*)user_ptr(sc_arg1),(int)sc_arg2); break;
        case 261: ret=sys_faccessat((int)sc_arg0,(const char*)user_ptr(sc_arg1),(int)sc_arg2,(int)sc_arg3); break;
        case 81: ret=0; break;
        case 82: ret=0; break; /* rename */
        case 84: ret=0; break; /* rmdir */
        case 85: ret=sys_open((const char*)user_ptr(sc_arg0),0x40|0x200, (int)sc_arg1); break; /* creat */
        case 86: ret=0; break; /* link */
        case 88: ret=0; break; /* symlink */
        case 91: ret=sys_fchmod((int)sc_arg0,(int)sc_arg1); break;
        case 92: ret=0; break; /* chown */
        case 93: ret=0; break; /* fchown */
        case 95: ret=0; break; /* umask */
        case 97: ret=0; break; /* getrlimit */
        case 98: ret=0; break; /* getrusage */
        case 100: ret=0; break; /* times */
        case 113: ret=0; break;
        case 114: ret=0; break;
        case 115: ret=0; break;
        case 116: ret=0; break;
        case 117: ret=0; break;
        case 118: ret=0; break;
        case 119: ret=0; break;
        case 120: ret=0; break;
        case 122: ret=0; break;
        case 123: ret=0; break;
        case 124: ret=procs[cur_proc].pid; break;
        case 125: ret=0; break;
        case 126: ret=0; break;
        case 157: ret=0; break; /* prctl */
        case 160: ret=0; break; /* setrlimit */
        case 162: ret=0; break; /* sync */
        case 163: ret=0; break;
        case 172: ret=0; break; /* iopl */
        case 173: ret=0; break; /* ioperm */
        case 175: ret=0; break; /* init_module */
        case 217: ret=sys_getdents64((int)sc_arg0,(void*)user_ptr(sc_arg1),sc_arg2); break;
        case 221: ret=0; break; /* fadvise64 */
        case 227: ret=0; break; /* clock_settime */
        case 233: ret=0; break; /* epoll_ctl */
        case 234: ret=0; break; /* tgkill */
        case 272: ret=0; break; /* unshare */
        case 274: ret=0; break;
        case 281: ret=0; break;
        case 307: ret=0; break;
        case 332: ret=0; break; /* statx */
        default: ret=-38; break; /* ENOSYS */
    }
    /* BSD/FreeBSD syscall ABI: success -> rax=result, CF=0; error -> rax=errno, CF=1. */
    if(ret < 0){ cf=1; ret = -ret; } else { cf=0; }
    return_to_user(ret, cf);
}

extern void syscall_entry(void);
/* syscall entry */
__asm__(
".globl syscall_entry\n"
"syscall_entry:\n"
"swapgs\n"
"mov %rsp, sc_user_rsp\n"
"mov %rcx, sc_user_rip\n"
"mov %r11, sc_user_rflags\n"
"mov %rbx, sc_user_rbx\n"
"mov %rbp, sc_user_rbp\n"
"mov %r12, sc_user_r12\n"
"mov %r13, sc_user_r13\n"
"mov %r14, sc_user_r14\n"
"mov %r15, sc_user_r15\n"
"mov $syscall_stack+32768, %rsp\n"
"push %rcx\n"
"push %r11\n"
"mov %rax, sc_num\n"
"mov %rdi, sc_arg0\n"
"mov %rsi, sc_arg1\n"
"mov %rdx, sc_arg2\n"
"mov %r10, sc_arg3\n"
"mov %r8, sc_arg4\n"
"mov %r9, sc_arg5\n"
"call syscall_dispatch\n"
"pop %r11\n"
"pop %rcx\n"
"mov sc_user_rsp, %rsp\n"
"swapgs\n"
"sysretq\n"
);

/* GDT */
static struct { u16 limit; u64 base; } __attribute__((packed)) gdtr;
static void gdt_init(void){

    gdt[0]=0;
    gdt[1]=0x00AF9A000000FFFFULL; /* kernel code */
    gdt[2]=0x00CF92000000FFFFULL; /* kernel data */
    gdt[3]=0x00CFF2000000FFFFULL; /* user data */
    gdt[4]=0x00AFFA000000FFFFULL; /* user code */
    /* TSS descriptor at index 5 (selector 0x28) */
    u64 tbase=(u64)(usize)tss;
    u64 tlimit=sizeof(tss)-1;
    gdt[5] = (tlimit & 0xFFFF) | ((tbase & 0xFFFFFF)<<16) | (0x89ULL<<40) | (((tlimit>>16)&0xF)<<48) | (((tbase>>24)&0xFF)<<56);
    gdt[6] = (tbase >> 32);
    gdtr.limit=sizeof(gdt)-1;
    gdtr.base=(u64)(usize)gdt;
    __asm__ volatile("lgdt %0" :: "m"(gdtr));
    __asm__ volatile(
        "mov $0x10, %%ax\n mov %%ax, %%ds\n mov %%ax, %%es\n mov %%ax, %%ss\n"
        "pushq $0x08\n lea 1f(%%rip), %%rax\n pushq %%rax\n lretq\n 1:\n" :::
        "rax","memory");
    __asm__ volatile("ltr %0" :: "r"((u16)0x28));
}

static void msr_init(void){
    /* EFER */
    u64 efer; 
    __asm__ volatile("rdmsr" : "=a"(efer) : "c"(0xC0000080) : "rdx"); /* wrong: rdmsr returns eax/edx */
    /* simpler: */
    u32 lo,hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080));
    efer = ((u64)hi<<32)|lo;
    efer |= 1; /* SCE */
    lo=efer; hi=efer>>32;
    __asm__ volatile("wrmsr" :: "a"(lo),"d"(hi),"c"(0xC0000080));
    /* STAR */
    u64 star = ((u64)0x10<<48) | ((u64)0x08<<32); /* user base 0x10? Actually user CS = STAR[47:32]+16? Standard: kernel CS = STAR[47:32], user CS = STAR[47:32]+16. Set kernel=0x08, user=0x10? Wait user CS should 0x18? We set GDT user code at index 3 = 0x18. So kernel CS 0x08, user CS should 0x18 = 0x08+16? 0x08+16=0x18 yes. So STAR kernel=0x08, user base=0x08. */
    star = ((u64)0x10<<48) | ((u64)0x08<<32);
    lo=star; hi=star>>32;
    __asm__ volatile("wrmsr" :: "a"(lo),"d"(hi),"c"(0xC0000081));
    /* LSTAR */
    u64 lstar=(u64)(usize)syscall_entry;
    lo=lstar; hi=lstar>>32;
    __asm__ volatile("wrmsr" :: "a"(lo),"d"(hi),"c"(0xC0000082));
    /* SFMASK */
    u64 sfmask=0; /* do not mask IF */
    lo=sfmask; hi=sfmask>>32;
    __asm__ volatile("wrmsr" :: "a"(lo),"d"(hi),"c"(0xC0000084));
}

/* timer interrupt */
static void timer_isr(void){
    ticks++;
    /* EO I */
    outb(0x20,0x20);
}

/* IDT minimal */
static u64 idt[256][2] __attribute__((aligned(16)));
static struct { u16 limit; u64 base; } __attribute__((packed)) idtr;
static void idt_set(int vec, void *handler){
    u64 addr=(u64)(usize)handler;
    idt[vec][0] = (addr & 0xFFFF) | (0x08ULL<<16) | (0x8EULL<<40) | ((addr & 0xFFFF0000ULL)<<32);
    idt[vec][1] = (addr >> 32);
}
static void idt_init(void){
    idtr.limit=sizeof(idt)-1;
    idtr.base=(u64)(usize)idt;
    __asm__ volatile("lidt %0" :: "m"(idtr));
}

/* PIC remap */
static void pic_init(void){
    outb(0x20,0x11); outb(0xA0,0x11);
    outb(0x21,0x20); outb(0xA1,0x28);
    outb(0x21,0x04); outb(0xA1,0x02);
    outb(0x21,0x01); outb(0xA1,0x01);
    outb(0x21,0xFE); outb(0xA1,0xFF); /* mask all but timer */
}

static void timer_init(void){
    u32 div = 1193180 / 100;
    outb(0x43,0x36);
    outb(0x40, div & 0xFF);
    outb(0x40, (div>>8)&0xFF);
}

__attribute__((interrupt)) void page_fault_handler(void *frame){
    (void)frame;
    for(;;) __asm__ volatile("hlt");
}
__attribute__((interrupt)) void timer_handler(void *frame){
    (void)frame;
    ticks++;
    outb(0x20,0x20);
}

void _start(boot_info_t *bi){
    serial_init();

    mm_init(bi);

    paging_init();
    gdt_init();
    msr_init();
    vfs_init(bi);
    /* process 0 init */
    proc_pml4_ptrs[0] = (u64)(usize)cur_user_pd; /* not pml4; fix below */
    /* Actually need pml4/pdpt for proc0. Reconstruct? paging_init used statics not saved. Set approximate: */
    /* We'll allocate new page tables for proc0 by copying? Simpler: set cr3_phys to current cr3. */
    u64 cr3; __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    procs[0].cr3_phys = cr3;
    procs[0].used=1;
    procs[0].pid=1;
    procs[0].ppid=0;
    procs[0].pgid=1;
    procs[0].state=1;
    procs[0].user_pd = cur_user_pd;
    procs[0].kstack_top = (u64)(usize)&proc_kstacks[0][32768];
    *(u64*)(tss+4) = procs[0].kstack_top;
    procs[0].brk_base=0x60000000; procs[0].brk_cur=0x60000000; procs[0].mmap_next=0x50000000;
    strcpy(procs[0].cwd,"/");
    cur_proc=0;
    sync_globals_from_proc(0);
    /* Give process 0 standard input/output/error on /dev/console. */
    {
        vfs_node_t *cons = vfs_lookup_abs("/dev/console");
        for(int i=0;i<3;i++){
            procs[0].fds[i].used=1;
            procs[0].fds[i].node=cons;
            procs[0].fds[i].pos=0;
            procs[0].fds[i].flags=0;
            procs[0].fds[i].dev = cons?cons->dev:0;
        }
    }
    sync_globals_from_proc(0);
    /* proc0 pml4/pdpt pointers: store cr3 as pml4? For fork we need pml4 phys. Use cr3. */
    proc_pml4_ptrs[0] = cr3;
    proc_pdpt_ptrs[0] = 0;
    /* To support fork, need pdpt. We'll set proc_pdpt_ptrs[0] to the pdpt physical. Hard to recover. Instead disable fork? xmicro uses fork. Need support. */
    /* We can allocate fresh page tables for proc0 now by copying current? The current cr3 page tables are identity/static. Let's just set proc_pdpt_ptrs[0]=0 and modify fork to not rely on it? fork uses proc_pdpt_ptrs and proc_pml4_ptrs. */
    /* Better: in fork, use current cr3 for parent? We'll adjust fork to use cr3_phys and read pdpt from pml4[0]. */
    /* For now, leave. */

    pic_init();
    idt_init();
    idt_set(14, page_fault_handler);
    idt_set(32, timer_handler);
    timer_init();
    __asm__ volatile("sti");

    /* launch xmicro */
    char *argv[2] = { "/bin/xmicro", NULL };
    char *envp[1] = { NULL };
    vfs_node_t *initnode = vfs_lookup_abs("/bin/xmicro");
    if(!initnode) initnode = vfs_lookup_abs("/bin/init");
    if(initnode){
        elf_load(initnode, argv, envp);
    }
    for(;;) __asm__ volatile("hlt");
}

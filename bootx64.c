/* bootx64.c - single-file EFI64 loader for xmicro nanokernel */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

typedef unsigned char  UINT8;
typedef unsigned short UINT16;
typedef unsigned int   UINT32;
typedef unsigned long  UINT64;
typedef long           INTN;
typedef unsigned long  UINTN;
typedef UINT64         EFI_STATUS;
typedef UINT64         EFI_PHYSICAL_ADDRESS;
typedef UINT64         EFI_VIRTUAL_ADDRESS;
typedef void          *EFI_HANDLE;
typedef UINT16         CHAR16;

#define EFIAPI __attribute__((ms_abi))
#ifndef NULL
#define NULL ((void*)0)
#endif
#define EFI_SUCCESS 0

#define EFI_ERROR(x) ((x) & (1ULL<<63))

typedef struct { UINT32 Data1; UINT16 Data2; UINT16 Data3; UINT8 Data4[8]; } EFI_GUID;

typedef struct { UINT64 Signature; UINT32 Revision; UINT32 HeaderSize; UINT32 CRC32; UINT32 Reserved; } EFI_TABLE_HEADER;

typedef struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;

typedef EFI_STATUS (EFIAPI *EFI_TEXT_STRING)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, CHAR16 *String);
struct _EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL {
    EFI_STATUS (EFIAPI *Reset)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, UINT8 ExtendedVerification);
    EFI_TEXT_STRING OutputString;
    void *TestString; void *QueryMode; void *SetMode; void *SetAttribute; void *ClearScreen;
    void *SetCursorPosition; void *EnableCursor; void *Mode;
};

typedef EFI_STATUS (EFIAPI *EFI_ALLOCATE_PAGES)(UINTN Type, UINTN MemoryType, UINTN Pages, EFI_PHYSICAL_ADDRESS *Memory);
typedef EFI_STATUS (EFIAPI *EFI_FREE_PAGES)(EFI_PHYSICAL_ADDRESS Memory, UINTN Pages);
typedef EFI_STATUS (EFIAPI *EFI_GET_MEMORY_MAP)(UINTN *MemoryMapSize, void *MemoryMap, UINTN *MapKey, UINTN *DescriptorSize, UINT32 *DescriptorVersion);
typedef EFI_STATUS (EFIAPI *EFI_ALLOCATE_POOL)(UINTN PoolType, UINTN Size, void **Buffer);
typedef EFI_STATUS (EFIAPI *EFI_FREE_POOL)(void *Buffer);
typedef EFI_STATUS (EFIAPI *EFI_HANDLE_PROTOCOL)(EFI_HANDLE Handle, EFI_GUID *Protocol, void **Interface);
typedef EFI_STATUS (EFIAPI *EFI_EXIT_BOOT_SERVICES)(EFI_HANDLE ImageHandle, UINTN MapKey);
typedef EFI_STATUS (EFIAPI *EFI_LOCATE_PROTOCOL)(EFI_GUID *Protocol, void *Registration, void **Interface);

typedef struct {
    EFI_TABLE_HEADER Hdr;
    void *RaiseTPL; void *RestoreTPL;
    EFI_ALLOCATE_PAGES AllocatePages;
    EFI_FREE_PAGES FreePages;
    EFI_GET_MEMORY_MAP GetMemoryMap;
    EFI_ALLOCATE_POOL AllocatePool;
    EFI_FREE_POOL FreePool;
    void *CreateEvent; void *SetTimer; void *WaitForEvent; void *SignalEvent; void *CloseEvent; void *CheckEvent;
    void *InstallProtocolInterface; void *ReinstallProtocolInterface; void *UninstallProtocolInterface;
    EFI_HANDLE_PROTOCOL HandleProtocol;
    void *Reserved;
    void *RegisterProtocolNotify; void *LocateHandle; void *LocateDevicePath; void *InstallConfigurationTable;
    void *ImageLoad; void *ImageStart; void *Exit; void *UnloadImage;
    EFI_EXIT_BOOT_SERVICES ExitBootServices;
    void *GetNextMonotonicCount; void *Stall; void *SetWatchdogTimer;
    void *ConnectController; void *DisconnectController; void *OpenProtocol;
    void *CloseProtocol; void *OpenProtocolInformation; void *ProtocolsPerHandle;
    void *LocateHandleBuffer;
    EFI_LOCATE_PROTOCOL LocateProtocol;
} EFI_BOOT_SERVICES;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    CHAR16 *FirmwareVendor;
    UINT32 FirmwareRevision;
    EFI_HANDLE ConsoleInHandle; void *ConIn;
    EFI_HANDLE ConsoleOutHandle; EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;
    EFI_HANDLE StandardErrorHandle; void *StdErr;
    void *RuntimeServices;
    EFI_BOOT_SERVICES *BootServices;
    UINTN NumberOfTableEntries;
    void *ConfigurationTable;
} EFI_SYSTEM_TABLE;

typedef struct {
    UINT32 Revision;
    EFI_HANDLE ParentHandle;
    EFI_SYSTEM_TABLE *SystemTable;
    EFI_HANDLE DeviceHandle;
    void *FilePath; void *Reserved;
    UINT32 LoadOptionsSize; void *LoadOptions;
    void *ImageBase; UINT64 ImageSize;
    UINTN ImageCodeType; UINTN ImageDataType;
    void *Unload;
} EFI_LOADED_IMAGE_PROTOCOL;

typedef struct {
    UINT64 Revision;
    EFI_STATUS (EFIAPI *OpenVolume)(void *This, void **Root);
} EFI_SIMPLE_FILE_SYSTEM_PROTOCOL;

typedef struct {
    UINT64 Revision;
    EFI_STATUS (EFIAPI *Open)(void *This, void **NewHandle, CHAR16 *FileName, UINT64 OpenMode, UINT64 Attributes);
    EFI_STATUS (EFIAPI *Close)(void *This);
    EFI_STATUS (EFIAPI *Delete)(void *This);
    EFI_STATUS (EFIAPI *Read)(void *This, UINTN *BufferSize, void *Buffer);
    EFI_STATUS (EFIAPI *Write)(void *This, UINTN *BufferSize, void *Buffer);
    EFI_STATUS (EFIAPI *GetPosition)(void *This, UINT64 *Position);
    EFI_STATUS (EFIAPI *SetPosition)(void *This, UINT64 Position);
    EFI_STATUS (EFIAPI *GetInfo)(void *This, EFI_GUID *InformationType, UINTN *BufferSize, void *Buffer);
    EFI_STATUS (EFIAPI *SetInfo)(void *This, EFI_GUID *InformationType, UINTN BufferSize, void *Buffer);
    EFI_STATUS (EFIAPI *Flush)(void *This);
} EFI_FILE_PROTOCOL;

static EFI_GUID gEfiLoadedImageProtocolGuid = {0x5B1B31A1,0x9562,0x11d2,{0x8E,0x3F,0x00,0xA0,0xC9,0x69,0x72,0x3B}};
static EFI_GUID gEfiSimpleFileSystemProtocolGuid = {0x964e5b22,0x6459,0x11d2,{0x8e,0x39,0x0,0xa0,0xc9,0x69,0x72,0x3b}};
static EFI_GUID gEfiGraphicsOutputProtocolGuid = {0x9042a9de,0x23dc,0x4a38,{0x96,0xfb,0x7a,0xde,0xd0,0x80,0x51,0x6a}};

typedef struct { UINT32 Version, HorizontalResolution, VerticalResolution, PixelFormat;
                 UINT32 PixelInformation[4], PixelsPerScanLine; } EFI_GOP_MODE_INFO;
typedef struct { UINT32 MaxMode, Mode; EFI_GOP_MODE_INFO *Info; UINTN SizeOfInfo;
                 EFI_PHYSICAL_ADDRESS FrameBufferBase; UINTN FrameBufferSize; } EFI_GOP_MODE;
typedef struct { void *QueryMode; void *SetMode; void *Blt; EFI_GOP_MODE *Mode; } EFI_GRAPHICS_OUTPUT_PROTOCOL;

static EFI_SYSTEM_TABLE *ST;
static EFI_HANDLE ImageHandle;

static void print(CHAR16 *s){ if(ST && ST->ConOut && ST->ConOut->OutputString) ST->ConOut->OutputString(ST->ConOut, s); }
static void print_ascii(const char *s){ CHAR16 buf[256]; int i=0; for(i=0; s[i] && i<255; i++) buf[i]=s[i]; buf[i]=0; print(buf); }

/* boot info shared with kernel */
typedef struct { char name[32]; UINT64 addr; UINT64 size; } boot_module_t;

typedef struct {
    UINT32 magic; UINT32 version;
    UINT64 fb_addr; UINT32 fb_width, fb_height, fb_pitch; UINT32 fb_bpp;
    UINT32 fb_format; UINT32 fb_reserved;
    UINT64 fb_size;
    UINT32 fb_masks[4];
    UINT64 mmap_addr; UINT64 mmap_size; UINT64 mmap_desc_size; UINT32 mmap_desc_ver;
    UINT32 module_count; UINT64 modules_addr;
    UINT64 acpi_rsdp; UINT64 kernel_base; UINT64 kernel_size;
} boot_info_t;

#define BOOT_MAGIC 0x4B4E414E /* "NANK" little */
#define BOOT_MAX_MODULES 8

static boot_module_t modules[BOOT_MAX_MODULES];
static UINT32 module_count = 0;

static EFI_STATUS fs_open_root(void **root){
    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    EFI_STATUS st;
    st = ST->BootServices->HandleProtocol(ImageHandle, &gEfiLoadedImageProtocolGuid, (void**)&li);
    if(EFI_ERROR(st) || !li) return st;
    st = ST->BootServices->HandleProtocol(li->DeviceHandle, &gEfiSimpleFileSystemProtocolGuid, (void**)&fs);
    if(EFI_ERROR(st) || !fs) return st;
    return fs->OpenVolume(fs, root);
}

static EFI_STATUS file_read(EFI_FILE_PROTOCOL *root, CHAR16 *path, void **out_buf, UINT64 *out_size){
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS st;
    /* open */
    st = root->Open(root, (void**)&f, path, 0x0000000000000001ULL, 0);
    if(EFI_ERROR(st)) return st;
    /* read in 1MB chunks into a 4MB pool buffer */
    UINT64 cap = 4*1024*1024;
    void *buf = NULL;
    st = ST->BootServices->AllocatePool(2, cap, &buf);
    if(EFI_ERROR(st)){ f->Close(f); return st; }
    UINT64 total = 0;
    for(;;){
        UINTN chunk = 64*1024;
        if(total + chunk > cap){ break; }
        UINTN rd = chunk;
        st = f->Read(f, &rd, (UINT8*)buf + total);
        if(EFI_ERROR(st)){ f->Close(f); return st; }
        if(rd == 0) break;
        total += rd;
        if(rd < chunk) break;
    }
    f->Close(f);
    *out_buf = buf;
    *out_size = total;
    return EFI_SUCCESS;
}

static int try_load_file(EFI_FILE_PROTOCOL *root, CHAR16 *path, const char *modname){
    void *buf = NULL; UINT64 sz = 0;
    if(EFI_ERROR(file_read(root, path, &buf, &sz))) return -1;
    if(sz == 0) return -1;
    if(module_count >= BOOT_MAX_MODULES) return -1;
    for(int i=0; i<31 && modname[i]; i++) modules[module_count].name[i] = (char)modname[i];
    modules[module_count].name[31] = 0;
    modules[module_count].addr = (UINT64)buf;
    modules[module_count].size = sz;
    module_count++;
    return 0;
}

/* ELF64 structures */
typedef struct { UINT8 e_ident[16]; UINT16 e_type; UINT16 e_machine; UINT32 e_version; UINT64 e_entry; UINT64 e_phoff; UINT64 e_shoff; UINT32 e_flags; UINT16 e_ehsize; UINT16 e_phentsize; UINT16 e_phnum; UINT16 e_shentsize; UINT16 e_shnum; UINT16 e_shstrndx; } Elf64_Ehdr;
typedef struct { UINT32 p_type; UINT32 p_flags; UINT64 p_offset; UINT64 p_vaddr; UINT64 p_paddr; UINT64 p_filesz; UINT64 p_memsz; UINT64 p_align; } Elf64_Phdr;

static EFI_STATUS load_kernel(EFI_FILE_PROTOCOL *root, CHAR16 *path, boot_info_t *bi){
    void *buf = NULL; UINT64 sz = 0;
    EFI_STATUS st = file_read(root, path, &buf, &sz);
    if(EFI_ERROR(st)) return st;
    Elf64_Ehdr *eh = (Elf64_Ehdr*)buf;
    if(eh->e_ident[0]!=0x7f || eh->e_ident[1]!='E' || eh->e_ident[2]!='L' || eh->e_ident[3]!='F') return 1;
    if(eh->e_ident[4]!=2 || eh->e_ident[5]!=1) return 1; /* 64-bit little */
    /* load PT_LOAD */
    for(int i=0;i<eh->e_phnum;i++){
        Elf64_Phdr *ph = (Elf64_Phdr*)((UINT8*)buf + eh->e_phoff + i*eh->e_phentsize);
        if(ph->p_type != 1) continue;
        UINT64 base = ph->p_paddr ? ph->p_paddr : ph->p_vaddr;
        UINT64 pages = (ph->p_memsz + 4095)/4096;
        EFI_PHYSICAL_ADDRESS addr = base;
        st = ST->BootServices->AllocatePages(2, 2, pages, &addr); /* AllocateAddress, EfiLoaderData */
        if(EFI_ERROR(st)){ print_ascii("kernel page alloc failed\n"); return st; }
        /* zero and copy */
        for(UINT64 j=0;j<pages*4096;j++) ((UINT8*)(UINTN)addr)[j]=0;
        for(UINT64 j=0;j<ph->p_filesz;j++) ((UINT8*)(UINTN)addr)[j] = ((UINT8*)buf)[ph->p_offset + j];
    }
    bi->kernel_base = eh->e_entry;
    bi->kernel_size = sz;
    return EFI_SUCCESS;
}

static void halt_loop(void){ for(;;) __asm__ volatile("hlt"); }

EFIAPI EFI_STATUS efi_main(EFI_HANDLE handle, EFI_SYSTEM_TABLE *system_table){
    ST = system_table; ImageHandle = handle;
    print_ascii("xmicro nanokernel bootloader starting\n");
    EFI_FILE_PROTOCOL *root = NULL;
    EFI_STATUS st = fs_open_root((void**)&root);
    if(EFI_ERROR(st) || !root){ print_ascii("no filesystem\n"); halt_loop(); }

    /* kernel path */
    CHAR16 kpath1[] = L"\\EFI\\BOOT\\nanokernel.elf";
    CHAR16 kpath2[] = L"\\nanokernel.elf";

    boot_info_t *bi = NULL;
    st = ST->BootServices->AllocatePool(2, sizeof(boot_info_t), (void**)&bi);
    if(EFI_ERROR(st)){ print_ascii("bootinfo alloc fail\n"); halt_loop(); }
    for(UINTN i=0;i<sizeof(boot_info_t);i++) ((UINT8*)bi)[i]=0;
    bi->magic = BOOT_MAGIC; bi->version = 3;

    /* Capture the active UEFI GOP mode; do not change the firmware mode. */
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
    if(ST->BootServices->LocateProtocol &&
       !EFI_ERROR(ST->BootServices->LocateProtocol(&gEfiGraphicsOutputProtocolGuid, NULL, (void**)&gop)) &&
       gop && gop->Mode && gop->Mode->Info && gop->Mode->FrameBufferBase &&
       gop->Mode->Info->HorizontalResolution && gop->Mode->Info->VerticalResolution &&
       gop->Mode->Info->PixelsPerScanLine >= gop->Mode->Info->HorizontalResolution &&
       gop->Mode->Info->PixelsPerScanLine <= 0x3fffffffU &&
       gop->Mode->Info->PixelFormat <= 2) {
        EFI_GOP_MODE_INFO *gi = gop->Mode->Info;
        UINT64 need = (UINT64)gi->PixelsPerScanLine * (UINT64)gi->VerticalResolution * 4ULL;
        if(need && need <= gop->Mode->FrameBufferSize &&
           gop->Mode->FrameBufferBase && !(gop->Mode->FrameBufferBase & 0xFFFULL)) {
            bi->fb_addr = gop->Mode->FrameBufferBase;
            bi->fb_width = gi->HorizontalResolution;
            bi->fb_height = gi->VerticalResolution;
            bi->fb_pitch = gi->PixelsPerScanLine * 4U;
            bi->fb_bpp = 32;
            bi->fb_format = gi->PixelFormat;
            bi->fb_size = gop->Mode->FrameBufferSize;
            for(int m=0;m<4;m++) bi->fb_masks[m] = gi->PixelInformation[m];
            print_ascii("GOP framebuffer captured\n");
        }
    }
    if(!bi->fb_addr) print_ascii("GOP unavailable/unsupported; serial console only\n");

    if(EFI_ERROR(load_kernel(root, kpath1, bi))){
        if(EFI_ERROR(load_kernel(root, kpath2, bi))){ print_ascii("kernel not found\n"); halt_loop(); }
    }

    /* optional modules */
    try_load_file(root, L"\\EFI\\BOOT\\init.elf", "init");
    try_load_file(root, L"\\init.elf", "init");
    try_load_file(root, L"\\EFI\\BOOT\\xmicro", "xmicro");
    try_load_file(root, L"\\xmicro", "xmicro");
    /* avoid duplicate init/xmicro entries */
    /* (keep simple) */

    bi->module_count = module_count;
    /* modules array */
    boot_module_t *ma = NULL;
    st = ST->BootServices->AllocatePool(2, sizeof(boot_module_t)*BOOT_MAX_MODULES, (void**)&ma);
    if(EFI_ERROR(st)){ print_ascii("module array alloc fail\n"); halt_loop(); }
    for(int i=0;i<BOOT_MAX_MODULES;i++) ma[i]=modules[i];
    bi->modules_addr = (UINT64)ma;

    /* memory map */
    UINTN map_size = 0; UINTN map_key = 0; UINTN desc_size = 0; UINT32 desc_ver = 0;
    st = ST->BootServices->GetMemoryMap(&map_size, NULL, &map_key, &desc_size, &desc_ver);
    map_size += 2*desc_size + 4096;
    void *map = NULL;
    st = ST->BootServices->AllocatePool(2, map_size, &map);
    if(EFI_ERROR(st)){ print_ascii("map alloc fail\n"); halt_loop(); }
    for(;;){
        UINTN sz = map_size;
        st = ST->BootServices->GetMemoryMap(&sz, map, &map_key, &desc_size, &desc_ver);
        if(st == EFI_SUCCESS){ map_size = sz; break; }
        if(st == (EFI_STATUS)5){ /* buffer too small ~ EFI_BUFFER_TOO_SMALL */ 
            map_size = sz + desc_size*4;
            ST->BootServices->FreePool(map);
            st = ST->BootServices->AllocatePool(2, map_size, &map);
            if(EFI_ERROR(st)){ print_ascii("map realloc fail\n"); halt_loop(); }
            continue;
        }
        print_ascii("getmemorymap fail\n"); halt_loop();
    }
    bi->mmap_addr = (UINT64)map;
    bi->mmap_size = map_size;
    bi->mmap_desc_size = desc_size;
    bi->mmap_desc_ver = desc_ver;

    /* exit boot services */
    st = ST->BootServices->ExitBootServices(ImageHandle, map_key);
    if(EFI_ERROR(st)){
        /* retry map */
        UINTN sz = map_size;
        st = ST->BootServices->GetMemoryMap(&sz, map, &map_key, &desc_size, &desc_ver);
        if(EFI_ERROR(st)){ print_ascii("remap fail\n"); halt_loop(); }
        st = ST->BootServices->ExitBootServices(ImageHandle, map_key);
        if(EFI_ERROR(st)){ print_ascii("exitbootservices fail\n"); halt_loop(); }
    }

    /* jump to kernel entry (SysV ABI) */
    void (*entry)(boot_info_t*) = (void(*)(boot_info_t*))(UINTN)bi->kernel_base;
    __asm__ volatile("cli");
    entry(bi);
    halt_loop();
    return EFI_SUCCESS;
}
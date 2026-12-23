# Xmicro nanokernel – GOP framebuffer stage 3

## Implemented

- UEFI boot information is now version 3. `bootx64.c` passes the GOP framebuffer physical base, firmware-reported byte size, dimensions, byte pitch, 32-bpp format and the four bit masks.
- The kernel validates dimensions, pitch arithmetic, physical-address range, memory extent and GOP bitmask overlap before accepting the resource.
- Framebuffer pages are reserved in the physical page allocator bitmap.
- The low-1-GiB identity-map large pages that overlap GOP memory are switched to uncached (UC), avoiding a WB/UC alias for those physical 2-MiB regions.
- `/dev/fb0` is now a real mmap-backed device in the prototype ABI. `mmap()` supports `MAP_SHARED`, page-aligned offsets and bounded mappings. User PTEs map the physical framebuffer pages directly with `PWT|PCD` (UC) cache attributes; executable mappings are rejected.
- `ioctl(fd, XM_FB_IOCTL_GETINFO, &info)` returns geometry, pitch, GOP format, bit masks and usable byte size. The interface definition is in `xm_fb0.h`.
- Framebuffer `read()` and `write()` are rejected; applications must use `mmap()`.

## User ABI

Open `/dev/fb0`, query it with `XM_FB_IOCTL_GETINFO`, then map `info.size` bytes using `MAP_SHARED` and offset zero. The format is UEFI GOP PixelFormat: 0 is RGB-reserved-8, 1 is BGR-reserved-8, and 2 uses `masks[0..3]` (red, green, blue, reserved). `pitch` is the byte distance between scanlines and may be larger than `width * 4`.

This is a private ABI for the current prototype. The kernel currently dispatches FreeBSD-numbered syscalls (`ioctl=54`, `mmap=477`) and does **not** implement Linux fbdev ioctls.

## Cache and mapping policy

The userspace PTEs use `PWT|PCD`, selecting UC with the architectural default PAT. Where the GOP physical range falls inside the kernel's existing low-1-GiB identity map, the overlapping 2-MiB large-page PDEs receive the same UC attributes. This intentionally makes each touched 2-MiB window UC, rather than leaving a conflicting WB identity alias. The prototype does not yet configure WC PAT entries or audit arbitrary firmware MTRR/PAT programming.

The allocator only manages the first GiB and uses a single user virtual window `[1 GiB, 2 GiB)`. Framebuffer physical pages above 1 GiB are still mappable into this window because page-table leaves hold the physical addresses directly; they are not allocated as RAM by this allocator.

## Build verification

`make kernel-only` and `make check-kernel` complete successfully with the available compiler and linker. Both `nanokernel.elf` and `BOOTX64.EFI` are generated. Runtime UEFI/QEMU testing was not possible in the current environment because QEMU/OVMF tooling is not installed.

## Remaining blockers before Xmicro itself can run

This change creates the GOP framebuffer service, but it does not make the current `xmicro.c` executable on this kernel. The checked-in Xmicro source still uses Linux/glibc and an Intel DRM/i915 backend (`/dev/dri/card1`, libdrm, GEM/GTT/KMS), while this kernel still has a small FreeBSD-numbered syscall ABI, no dynamic linker, no i915 DRM driver, no task/process model, no UNIX sockets and no evdev input subsystem. The next integration step must choose either a deliberate Linux syscall/ELF compatibility layer or a freestanding port of Xmicro to this kernel ABI, and replace/port the DRM backend to the GOP framebuffer before attempting to launch it.

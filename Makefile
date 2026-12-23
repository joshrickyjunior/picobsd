CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -std=c11
DRM_CFLAGS := $(shell pkg-config --cflags libdrm libdrm_intel 2>/dev/null || echo -I/usr/include/libdrm)
LDLIBS  = -lm -ldrm -ldrm_intel

KERNEL_CFLAGS = -ffreestanding -fno-stack-protector -fno-stack-check -mno-red-zone \
                -mno-sse -mno-sse2 -mno-mmx -mno-80387 -fno-pic -fno-pie -O1 -Wall -Wextra -std=c11 \
                -I/usr/include/libdrm
BOOT_CFLAGS   = $(KERNEL_CFLAGS) -fshort-wchar -fno-ident -O2 -mcmodel=large
LD_KERNEL     = ld -Ttext=0x2000000 -e _start
LD_BOOT       = ld -mi386pep --subsystem 10 -e efi_main --disable-dynamicbase \
                --disable-high-entropy-va --no-insert-timestamp
BUILD         = /tmp

QEMU          ?= qemu-system-x86_64
OVMF          ?= /usr/share/ovmf/OVMF.fd
RUN_TIMEOUT   ?= 20

TARGET     = xmicro
FB_DEMO    = drm_fb
NANOKERNEL = nanokernel.elf
BOOTLOADER = BOOTX64.EFI
BOOX64     = boox64.efi
RAMDISK    = ramdisk.tar
CDROM      = cdrom.iso
REFIND     = refind-entry
PICOBSD    = picobsd.tar.gz
STAGES     = ramdisk-staging cdrom-staging picobsd-staging

all: $(TARGET) $(FB_DEMO) $(NANOKERNEL) $(BOOTLOADER) $(BOOX64) $(RAMDISK) $(CDROM) $(REFIND) $(PICOBSD)

$(TARGET): xmicro.c
	$(CC) $(CFLAGS) $(DRM_CFLAGS) -static -no-pie -Wl,-Ttext-segment=0x40000000 -o $@ $< $(LDLIBS) -lpciaccess -lz

$(FB_DEMO): drm_fb.c
	$(CC) $(CFLAGS) $(DRM_CFLAGS) -o $@ $< -ldrm

$(NANOKERNEL): nanokernel.c
	$(CC) $(KERNEL_CFLAGS) -c $< -o $(BUILD)/nanokernel.o
	$(LD_KERNEL) -o $@ $(BUILD)/nanokernel.o

$(BOOTLOADER): bootx64.c
	$(CC) $(BOOT_CFLAGS) -c $< -o $(BUILD)/bootx64.o
	$(LD_BOOT) -o $@ $(BUILD)/bootx64.o

$(BOOX64): $(BOOTLOADER)
	cp $< $@

$(STAGES): %-staging: $(NANOKERNEL) $(BOOTLOADER) $(BOOX64) $(TARGET)
	rm -rf $@
	mkdir -p $@/EFI/BOOT
	cp $(NANOKERNEL) $@/
	cp $(BOOTLOADER) $(BOOX64) $@/EFI/BOOT/
	cp $(TARGET) $@/EFI/BOOT/
	printf 'FS0:\\\\EFI\\\\BOOT\\\\BOOTX64.EFI\n' > $@/startup.nsh
	find $@ -exec touch -h -d @0 {} +

$(RAMDISK): ramdisk-staging
	tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --mode=go+u,go-w --format=gnu -cf $@ -C $< .
	rm -rf $<

$(CDROM): cdrom-staging
	SOURCE_DATE_EPOCH=0 xorriso -volume_date c 2020010100000000 -volume_date m 2020010100000000 -as mkisofs -r -J -V "XMICRO_NANO" \
		-eltorito-platform efi -e EFI/BOOT/$(BOOX64) -no-emul-boot \
		-o $@ $<
	rm -rf $<

run-iso: $(CDROM)
	timeout $(RUN_TIMEOUT) $(QEMU) -machine q35 -bios $(OVMF) -m 1024M -cdrom $< -boot d \
		-display none -serial stdio -monitor none -no-reboot

picobsd-staging: $(NANOKERNEL) $(BOOTLOADER) $(BOOX64) $(TARGET)
	rm -rf $@
	mkdir -p $@/EFI/BOOT
	cp $(NANOKERNEL) $@/
	cp $(BOOTLOADER) $(BOOX64) $@/EFI/BOOT/
	cp $(TARGET) $@/EFI/BOOT/
	printf 'FS0:\\\\EFI\\\\BOOT\\\\BOOTX64.EFI\n' > $@/startup.nsh
	find $@ -exec touch -h -d @0 {} +

$(PICOBSD): picobsd-staging
	tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --mode=go+u,go-w --format=gnu -czf $@ -C $< .
	rm -rf $<

$(REFIND): $(BOOX64)
	printf 'menuentry "Xmicro Nanokernel" {\n  icon /EFI/refind/icons/os_linux.png\n  volume "Xmicro"\n  loader /EFI/BOOT/%s\n  submenuentry "Boot nanokernel" {\n    loader /EFI/BOOT/%s\n  }\n}\n' "$(BOOX64)" "$(BOOX64)" > $@

clean:
	rm -f $(TARGET) $(FB_DEMO) $(NANOKERNEL) $(BOOTLOADER) $(BOOX64) $(RAMDISK) $(CDROM) $(REFIND) $(PICOBSD) $(BUILD)/nanokernel.o $(BUILD)/bootx64.o
	rm -rf $(STAGES)

.PHONY: all clean run-iso

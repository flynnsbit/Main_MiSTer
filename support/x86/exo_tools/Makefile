# Build all real-mode Z:\ DOSBox tools + MS-DOS 7.1 FAT16 VBR using NASM
NASM ?= nasm
OUT  ?= bin

TOOLS := IMGMOUNT.COM MOUNT.COM BOOT.COM CYCLES.COM CONFIG.COM \
         SBSETUP.COM MIXER.COM LOADFIX.COM VER.COM RESCAN.COM \
         KEYB.COM IPXNET.COM EXOEXIT.COM EXOSH.COM R200FIX.COM \
         CHOICE.COM

all: $(OUT) $(addprefix $(OUT)/,$(TOOLS)) $(OUT)/vbr_fat16.bin

$(OUT):
	mkdir -p $(OUT)

$(OUT)/IMGMOUNT.COM: imgmount.asm exo_ata.inc
	$(NASM) -f bin -o $@ imgmount.asm

$(OUT)/MOUNT.COM: mount.asm exo_ata.inc
	$(NASM) -f bin -o $@ mount.asm

$(OUT)/BOOT.COM: boot.asm exo_ata.inc
	$(NASM) -f bin -o $@ boot.asm

$(OUT)/CYCLES.COM: cycles.asm exo_ata.inc
	$(NASM) -f bin -o $@ cycles.asm

$(OUT)/CONFIG.COM: config.asm exo_ata.inc
	$(NASM) -f bin -o $@ config.asm

$(OUT)/SBSETUP.COM: sbsetup.asm
	$(NASM) -f bin -o $@ sbsetup.asm

$(OUT)/MIXER.COM: mixer.asm exo_ata.inc
	$(NASM) -f bin -o $@ mixer.asm

$(OUT)/LOADFIX.COM: loadfix.asm
	$(NASM) -f bin -o $@ loadfix.asm

$(OUT)/VER.COM: ver.asm
	$(NASM) -f bin -o $@ ver.asm

$(OUT)/RESCAN.COM: rescan.asm
	$(NASM) -f bin -o $@ rescan.asm

$(OUT)/KEYB.COM: keyb.asm
	$(NASM) -f bin -o $@ keyb.asm

$(OUT)/IPXNET.COM: ipxnet.asm
	$(NASM) -f bin -o $@ ipxnet.asm

$(OUT)/EXOEXIT.COM: exoexit.asm exo_ata.inc
	$(NASM) -f bin -o $@ exoexit.asm

$(OUT)/EXOSH.COM: exosh.asm
	$(NASM) -f bin -o $@ exosh.asm

$(OUT)/R200FIX.COM: r200fix.asm
	$(NASM) -f bin -o $@ r200fix.asm

$(OUT)/CHOICE.COM: choice.asm
	$(NASM) -f bin -o $@ choice.asm

$(OUT)/vbr_fat16.bin: vbr_fat16.asm
	$(NASM) -f bin -o $@ vbr_fat16.asm

clean:
	rm -rf $(OUT)

.PHONY: all clean

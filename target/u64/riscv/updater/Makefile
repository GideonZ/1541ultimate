
CROSS	     = riscv32-unknown-elf-
ELFTYPE      = elf32-littleriscv
ARCHITECTURE = riscv
# CPU architecture and ABI
MARCH ?= rv32im
MABI  ?= ilp32
# The core has no divider: link libraries built without the M extension
LIBMARCH ?= rv32i

include ../../../common/environment.mk

FPGA_PATH ?= ../../../../external

PRJ      ?= update

# What this updater writes: the FPGA image and the application that belongs to it.
# The updaters that change the processor (../reverter) set these to those of the other one.
FPGA_SOF ?= u64_riscv.sof
APP_PATH ?= ../ultimate
FINAL    =  $(RESULT)/$(PRJ).app $(RESULT)/$(PRJ).elf

SRCS_C   =	itu.c \
			dump_hex.c \
			codec.c \
			assert.c \
			profiler.c \
			croutine.c \
            event_groups.c \
            list.c \
            queue.c \
            tasks.c \
            timers.c \
            port.c \
            heap_3.c \
            ff.c \
            ffsystem.c \
            ffunicode.c \
            time.c \
            mdio.c \
            cmd_buffer.c \
            riscv_main.c
SRCS_CC	 =  memory.cc \
            i2c_drv.cc \
			small_printf.cc \
			flash.cc \
			at45_flash.cc \
			w25q_flash.cc \
            s25fl_flash.cc \
            s25fl_l_flash.cc \
			pattern.cc \
			config.cc \
			filemanager.cc \
			file_device.cc \
			file_partition.cc \
			filesystem_root.cc \
			init_function.cc \
			c64.cc \
			u64_machine.cc \
			screen.cc \
			screen_vt100.cc \
			keyboard_c64.cc \
			keyboard_usb.cc \
			keyboard_vt100.cc \
			mystring.cc \
			size_str.cc \
			rtc_i2c.cc \
			task_menu.cc \
			userinterface.cc \
			ui_elements.cc \
			stream.cc \
			host_stream.cc \
			prog_flash.cc \
			product.cc \
			stream_uart.cc \
			path.cc \
			blockdev.cc \
			blockdev_flash.cc \
			disk.cc \
			partition.cc \
			file_system.cc \
			diskio.cc \
			directory.cc \
			file.cc \
			filesystem_fat.cc \
			dma_uart.cc \
			esp32.cc \
			wifi_cmd.cc \
			\
			u2p_init.cc \
			usb_hwinit.cc \
			usb_base.cc \
			usb_device.cc \
			usb_hub.cc \
			usb_hid.cc \
			\
			update_u64.cc

VPATH +=	.
VPATH +=	$(PATH_SW)/FreeRTOS/Source/portable/risc-v
VPATH +=	$(PATH_SW)/FreeRTOS/Source/portable/risc-v/chip_specific_extensions/RV32I_CLINT_no_extensions
VPATH +=	$(PATH_SW)/portable/riscv
VPATH +=    $(PATH_SW)/application/update_u2p
VPATH +=    $(PATH_SW)/u64
VPATH +=    $(PATH_SW)/../html
VPATH +=    $(PATH_SW)/../doc/api
VPATH +=	$(PATH_SW)/wifi/raw_u64/main
VPATH +=	$(PATH_SW)/wifi/raw_u64/build/bootloader
VPATH +=	$(PATH_SW)/wifi/raw_u64/build/partition_table
VPATH +=	$(PATH_SW)/wifi/raw_u64/build
VPATH +=    $(FPGA_PATH)
VPATH +=    $(APP_PATH)/result

SRCS_ASM = update_binaries_u64.s

SRCS_ASMS = crt0.S port_asm.S

SRCS_6502 = 

SRCS_BIN =  chars.bin 1541.bin 1571.bin 1581.bin snds1541.bin snds1571.bin snds1581.bin bootloader.bin partition-table.bin bridge.bin

SRCS_HTML = index.html api.html
SRCS_JS = special.js cbm_prg_studio.js
SRCS_YAML = rest_api_openapi_u64.yaml

SRCS_IEC = 

SRCS_NANO = nano_minimal.nan

PATH_INC =  $(addprefix -I, $(VPATH))
OPTIONS  = -march=$(MARCH) -mabi=$(MABI) -ffunction-sections -fdata-sections -nostartfiles -mno-div
OPTIONS += -gdwarf-2 -Os -DRISCV -DU64=1 -DOS -DSAFEMODE=1 -DIOBASE=0x10000000 -DU2P_IO_BASE=0x10100000 -DCLOCK_FREQ=66666667 -Wno-write-strings -DRECOVERYAPP=1 $(UPDATE_DEFINES)
COPTIONS = $(OPTIONS) -std=gnu99
CPPOPT   = $(OPTIONS) -std=gnu++11 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fpermissive
LINK 	 = ../updater/linker.x
LFLAGS   = --gc-sections
LINKMETHOD = ld

include ../../../common/rules.mk

$(OUTPUT)/u64.pof: $(FPGA_SOF) u64.cof
	quartus_cpf -c u64.cof
	
u64.swp: $(OUTPUT)/u64.pof
	$(SWAP) -h $< $(OUTPUT)/$@ 290000 
	 
u64.chk: u64.swp
	@echo Calculating checksum of $< binary to $(@F)..
	@$(CHECKSUM) $(OUTPUT)/$(<F) $(OUTPUT)/$(@F)

ultimate.chk: $(APP_PATH)/result/ultimate.app
	@echo Calculating checksum of $< binary to $(@F)..
	@$(CHECKSUM) $< $(OUTPUT)/$(@F)

update_binaries_u64.o: u64.swp $(APP_PATH)/result/ultimate.app

$(APP_PATH)/result/ultimate.app::
	+$(MAKE) -C $(APP_PATH)

update_u64.o: update_u64.cc $(INCLUDES) $(CHK_BIN) ultimate.chk u64.chk
	@echo "Compiling $(notdir $<)"
	@cat $(addprefix $(OUTPUT)/,$(CHK_BIN)) $(OUTPUT)/ultimate.chk $(OUTPUT)/u64.chk >$(OUTPUT)/checksums.h
	@$(CPP) $(CPPOPT) $(PATH_INC) -B. -c -Wa,-ahlms=$(OUTPUT)/$(@:.o=.lst) -o $(OUTPUT)/$(@F) $<

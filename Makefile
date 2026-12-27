
APP_SPACE = python3 tools/app_space.py
OPENAPI = python3 tools/openapi/generate.py

# Host Python for `openapi_validate` only. It needs the validator in
# tools/openapi/requirements.txt, which nothing else in the build does, so point
# this at a virtual environment that has it rather than installing it globally:
#
#   make openapi_validate PYTHON=/path/to/venv/bin/python
PYTHON ?= python3

.PHONY: all app_space app_space_test d81_tracks_test observability_test lint_test host_tests openapi openapi_check openapi_test openapi_validate

all: esp32 u2_rv u2plus u2pl u64 u64ii
	@$(APP_SPACE) report

app_space:
	@$(APP_SPACE) report

app_space_test:
	@python3 tools/test_app_space.py

d81_tracks_test:
	@tmpdir=$$(mktemp -d); trap 'rm -rf "$$tmpdir"' EXIT; \
	$(CXX) -std=c++11 -fsanitize=address,undefined \
	$(if $(filter Linux,$(shell uname -s)),-static-libasan -static-libubsan) \
	-fno-omit-frame-pointer \
	-Isoftware/drive software/drive/mfmdisk.cc software/test/drive/mfmdisk_tracks_test.cc -o "$$tmpdir/test"; \
	"$$tmpdir/test"

# The observability harness: the report generator, the console capture, the
# device double and everything else that watches a gate run. Needs no device
# and no network beyond loopback, and is the same module the gate runs as its
# `observability` suite.
observability_test:
	@python3 tests/lib/observability_test.py

# The lint over tests/ and run-tests, with the rules in tests/ruff.toml.
# Needs ruff: python3 -m pip install -r tests/requirements-lint.txt
lint_test:
	@python3 tests/lib/lint_test.py

# The OpenAPI documents of the REST API, one per product family. `openapi_check`
# is the gate: it rebuilds them in memory and fails when the committed copies
# differ.
openapi:
	@$(OPENAPI) generate

openapi_check:
	@$(OPENAPI) check

openapi_test:
	@python3 -m unittest discover -s tools/openapi -p "test_*.py"

# The committed documents against the OpenAPI 3.1 specification itself, by the
# validator's own command line rather than through anything written here. Kept
# out of `openapi_check` and out of the firmware targets because it needs host
# packages the firmware build does not: it is its own CI step, so a package that
# will not install is reported as that rather than as a stale document.
openapi_validate:
	@$(PYTHON) -c "import openapi_spec_validator" 2>/dev/null || { \
	  echo "openapi_validate needs the validator in tools/openapi/requirements.txt:"; \
	  echo "    python3 -m pip install --target /tmp/openapi-packages -r tools/openapi/requirements.txt"; \
	  echo "    PYTHONPATH=/tmp/openapi-packages make openapi_validate"; \
	  echo "or point PYTHON at an interpreter that already has it:"; \
	  echo "    make openapi_validate PYTHON=/path/to/venv/bin/python"; \
	  exit 2; }
	@$(PYTHON) -m openapi_spec_validator --validation-errors all `$(OPENAPI) paths`

# Unit tests that run on the build host rather than on the device. Kept out of
# the firmware targets deliberately: those build with a cross compiler, and
# these need a host g++.
host_tests:
	@$(MAKE) -C software/system/tests
	@$(MAKE) -C software/filemanager/tests
	@$(MAKE) -C software/filetypes/tests
	@$(MAKE) -C software/io/usb/tests
	@$(MAKE) -C target/pc/linux/configiotest test
	@$(MAKE) -C target/pc/linux/powerstate test
	@$(MAKE) -C target/pc/linux/wolmagic test
	@$(MAKE) -C target/pc/linux/wifireply test
	@$(MAKE) -C software/wifi/size_tests test
	@$(MAKE) -C software/io/wifi/tests
	@$(MAKE) -C software/io/i2c/tests
	@$(MAKE) -C software/io/tape/tests
	@$(MAKE) -C software/io/tape/tests/controller
	@$(MAKE) -C software/wifi/tests
	@$(MAKE) -C software/wifi/uart_tests
	@$(MAKE) -C target/pc/linux/recoverymanifest test
	@$(MAKE) -C target/pc/linux/recoveryimage test
	@$(MAKE) -C target/pc/linux/recoveryurl test
	@$(MAKE) -C target/pc/linux/c64mem test
	@$(MAKE) -C target/pc/linux/sdcard test
	@$(MAKE) -C target/pc/linux/rasterwait test
	@$(MAKE) -C target/pc/linux/socketdma test
	@$(MAKE) -C target/pc/linux/syslog test
	@$(MAKE) -C target/pc/linux/dhcp test
	@$(MAKE) -C target/pc/linux/confighook test
	@$(MAKE) -C target/pc/linux/ucitargets test
	@$(MAKE) -C target/pc/linux/httpdbody test
	@$(MAKE) -C software/io/acia/tests
	@$(MAKE) -C software/userinterface/tests

esp32: esp32_raw_u64 esp32_raw_c3 esp32_u64ctrl

esp32_clean: esp32_raw_u64_clean esp32_raw_c3_clean esp32_u64ctrl_clean

esp32_raw_u64:
	@cd software/wifi/raw_u64 && idf.py build

esp32_raw_u64_clean:
	@cd software/wifi/raw_u64 && idf.py clean

esp32_raw_c3:
	@cd software/wifi/raw_c3 && idf.py build

esp32_raw_c3_clean:
	@cd software/wifi/raw_c3 && idf.py clean

esp32_u64ctrl:
	@cd software/u64ctrl && idf.py build

esp32_u64ctrl_clean:
	@cd software/u64ctrl && idf.py clean

u2:
	@$(MAKE) -C tools
	@$(MAKE) -C target/fpga/mb700
	@$(MAKE) -C target/fpga/mb700dd
	@$(MAKE) -C target/fpga/mb700gm
	@$(MAKE) -C target/u2/microblaze/mb_lwip
	@$(MAKE) -C target/u2/microblaze/mb_boot
	@$(MAKE) -C target/u2/microblaze/mb_boot_dd
	@$(MAKE) -C target/u2/microblaze/mb_boot_gm
	@$(MAKE) -C target/u2/microblaze/mb_boot2
	@$(MAKE) -C target/u2/microblaze/mb_ultimate
	@$(MAKE) -C target/u2/microblaze/mb_update
	@$(MAKE) -C target/u2/microblaze/mb_update_dd
	@$(MAKE) -C target/u2/microblaze/mb_update_gm
	@cp target/u2/microblaze/mb_update/result/update.u2u ./update_audio.u2u
	@cp target/u2/microblaze/mb_update_dd/result/update.u2u ./update_dual_drive_acia.u2u
	@cp target/u2/microblaze/mb_update_gm/result/update.u2u ./update_dual_drive_gmod2.u2u

u2_rv_loader:
	@$(MAKE) -C tools
	@$(MAKE) -C target/u2/riscv/loader
	@$(MAKE) -C target/fpga/rv700_loader

fpga_depends::
	@touch software/nios_solo_bsp/Makefile
	@touch software/nios_solo_bsp/public.mk
	@touch software/nios_appl_bsp/Makefile
	@touch software/nios_appl_bsp/public.mk
	@$(MAKE) -C tools
	@$(MAKE) -C target/u2/riscv/boot1
	@$(MAKE) -C target/u2/riscv/boot2
	@$(MAKE) -C software/nios_solo_bsp
	@$(MAKE) -C software/nios_appl_bsp
	@$(MAKE) -C target/u2plus/nios/boot_recovery
	@$(MAKE) -C target/u2plus/nios/boot_run
	@$(MAKE) -C target/u2plus_L/rvlite/bootloader
	@cd target/fpga/depends && ./make_depends.sh

esp_depends::
	@cd software && python3 esp_depends.py >esp_depends.txt

u2_rv: app_space_test openapi_check
	@$(MAKE) -C tools
	@$(MAKE) -C target/u2/riscv/boot1
	@$(MAKE) -C target/u2/riscv/boot2
	@$(MAKE) -C target/libs/riscv/lwip
	@$(MAKE) -C target/u2/riscv/ultimate
	@$(APP_SPACE) measure u2
	@$(MAKE) -C target/fpga/rv700dd
	@$(MAKE) -C target/fpga/rv700au
	@$(MAKE) -C target/u2/riscv/updater
	@cp target/u2/riscv/updater/result/update.u2r ./update.u2r

u2_rv_swonly: app_space_test openapi_check
	@$(MAKE) -C tools
	@$(MAKE) -C target/libs/riscv/lwip
	@$(MAKE) -C target/u2/riscv/ultimate
	@$(APP_SPACE) measure u2
	@$(MAKE) -C target/u2/riscv/updater
	@cp target/u2/riscv/updater/result/update.u2r ./update.u2r

u2_mb_to_rv:
	@$(MAKE) u2_rv
	@$(MAKE) -C target/u2/microblaze/mb_lwip
	@$(MAKE) -C target/u2/microblaze/mb_update_to_rv
	@cp target/u2/microblaze/mb_update_to_rv/result/update.u2u ./update_to_rv.u2u

u2_rv_revert:
	@$(MAKE) u2
	@$(MAKE) u2_rv
	@$(MAKE) -C target/u2/riscv/reverter
	@cp target/u2/riscv/reverter/result/revert.u2r ./revert_to_mb.u2r

mb:
	@$(MAKE) -C tools
	@$(MAKE) -C target/u2/microblaze/mb_lwip
	@$(MAKE) -C target/u2/microblaze/mb_boot
	@$(MAKE) -C target/u2/microblaze/mb_boot_dd
	@$(MAKE) -C target/u2/microblaze/mb_boot_gm
	@$(MAKE) -C target/u2/microblaze/mb_boot2
	@$(MAKE) -C target/u2/microblaze/mb_ultimate
	@$(MAKE) -C target/u2/microblaze/mb_update
	@$(MAKE) -C target/u2/microblaze/mb_update_dd
	@$(MAKE) -C target/u2/microblaze/mb_update_gm
	@cp target/u2/microblaze/mb_update/result/update.u2u ./update_audio.u2u
	@cp target/u2/microblaze/mb_update_dd/result/update.u2u ./update_dual_drive_acia.u2u
	@cp target/u2/microblaze/mb_update_gm/result/update.u2u ./update_dual_drive_gmod2.u2u

niosclean:
	@$(MAKE) -C target/libs/nios2/lwip clean
	@$(MAKE) -C target/u2plus/nios/boot_recovery clean
	@$(MAKE) -C target/u2plus/nios/boot_run clean
	@$(MAKE) -C target/u2plus/nios/ultimate clean
	@$(MAKE) -C target/u2plus/nios/recovery clean
	@$(MAKE) -C target/u2plus/nios/flash clean
	@$(MAKE) -C target/u2plus/nios/updater clean

niosboot:
	@$(MAKE) -C target/libs/nios2/lwip
	@$(MAKE) -C target/u2plus/nios/boot_recovery
	@$(MAKE) -C target/u2plus/nios/boot_run
	@$(MAKE) -C software/nios_solo_bsp
	@$(MAKE) -C software/nios_appl_bsp

u2plus: app_space_test openapi_check
	@touch software/nios_solo_bsp/Makefile
	@touch software/nios_solo_bsp/public.mk
	@touch software/nios_appl_bsp/Makefile
	@touch software/nios_appl_bsp/public.mk
	@$(MAKE) -C tools
	@$(MAKE) -C software/nios_solo_bsp
	@$(MAKE) -C software/nios_appl_bsp
	@$(MAKE) -C target/libs/nios2/lwip
	@$(MAKE) -C target/u2plus/nios/boot_recovery
	@$(MAKE) -C target/u2plus/nios/boot_run
	@$(MAKE) -C target/fpga/u2plus_recovery
	@$(MAKE) -C target/fpga/u2plus_run
	@$(MAKE) -C target/u2plus/nios/ultimate
	@$(APP_SPACE) measure u2plus
	@$(MAKE) -C target/u2plus/nios/recovery
	@$(MAKE) -C target/u2plus/nios/updater
	@cp target/u2plus/nios/updater/result/update.app ./update.u2p

u2p_tester:
	@$(MAKE) -C target/libs/nios2/lwip
	@$(MAKE) -C target/tester_u2p/nios/testboot
	@$(MAKE) -C target/tester_u2p/nios/dutboot
	@$(MAKE) -C target/fpga/testdut
	@$(MAKE) -C target/fpga/testexec
	@touch software/nios_dut_bsp/Makefile
	@touch software/nios_dut_bsp/public.mk
	@touch software/nios_tester_bsp/Makefile
	@touch software/nios_tester_bsp/public.mk
	@$(MAKE) -C software/nios_dut_bsp
	@$(MAKE) -C software/nios_tester_bsp
	@$(MAKE) -C target/tester_u2p/nios/dut clean
	@$(MAKE) -C target/tester_u2p/nios/tester clean
	@$(MAKE) -C target/tester_u2p/nios/testloader clean
	@$(MAKE) -C target/tester_u2p/nios/testflasher clean
	@$(MAKE) -C target/tester_u2p/nios/dut
	@$(MAKE) -C target/tester_u2p/nios/testloader
	@$(MAKE) -C target/tester_u2p/nios/tester
	@$(MAKE) -C target/tester_u2p/nios/testflasher
	@$(MAKE) -C target/tester_package force
	@$(MAKE) -C target/tester_package force

u2p_tester_sw:
	@$(MAKE) -C target/libs/nios2/lwip
	@touch software/nios_dut_bsp/Makefile
	@touch software/nios_dut_bsp/public.mk
	@touch software/nios_tester_bsp/Makefile
	@touch software/nios_tester_bsp/public.mk
	@$(MAKE) -C software/nios_dut_bsp
	@$(MAKE) -C software/nios_tester_bsp
	@$(MAKE) -C target/tester_u2p/nios/dut clean
	@$(MAKE) -C target/tester_u2p/nios/tester clean
	@$(MAKE) -C target/tester_u2p/nios/testloader clean
	@$(MAKE) -C target/tester_u2p/nios/testflasher clean
	@$(MAKE) -C target/tester_u2p/nios/dut
	@$(MAKE) -C target/tester_u2p/nios/testloader
	@$(MAKE) -C target/tester_u2p/nios/tester
	@$(MAKE) -C target/tester_u2p/nios/testflasher
	@$(MAKE) -C target/tester_package force
	@$(MAKE) -C target/tester_package force

clean: esp32_clean
	@$(MAKE) -C tools clean
	@rm -f ./update*.u2*
	@rm -f ./update.u64
	@rm -rf target/fpga/mb700/work
	@rm -rf target/fpga/mb700dd/work
	@rm -rf target/fpga/mb700gm/work
	@rm -rf target/fpga/rv700dd/rv700dd
	@rm -rf target/fpga/rv700au/work
	@rm -rf target/fpga/rv700_loader/work
	@rm -rf target/fpga/_xm*
	@rm -rf target/fpga/x*
	@rm -rf target/fpga/*.x*
	@rm -rf `find target -name result`
	@rm -rf `find target -name output`

sw_clean:
	@rm -f ./update*.u2*
	@rm -f ./update.u64
	@rm -rf `find target -name result`
	@rm -rf `find target -name output`

mb_clean:
	@rm -f ./update*.u2u
	@rm -rf `find target/u2/microblaze/mb* -name result`
	@rm -rf `find target/u2/microblaze/mb* -name output`

u2plus_swonly: app_space_test openapi_check
	@touch software/nios_solo_bsp/Makefile
	@touch software/nios_solo_bsp/public.mk
	@touch software/nios_appl_bsp/Makefile
	@touch software/nios_appl_bsp/public.mk
	@$(MAKE) -C tools
	@$(MAKE) -C software/nios_solo_bsp
	@$(MAKE) -C software/nios_appl_bsp
	@$(MAKE) -C target/libs/nios2/lwip
	@$(MAKE) -C target/u2plus/nios/ultimate
	@$(APP_SPACE) measure u2plus
	@$(MAKE) -C target/u2plus/nios/recovery
	@$(MAKE) -C target/u2plus/nios/updater
	@cp target/u2plus/nios/updater/result/update.app ./update.u2p

u2plus_swapply:
	@$(MAKE) -C tools
	@$(MAKE) -C software/nios_solo_bsp
	@$(MAKE) -C software/nios_appl_bsp
	@$(MAKE) -C target/libs/nios2/lwip
	@$(MAKE) -C target/u2plus/nios/ultimate
	nios2-download -g target/u2plus/nios/ultimate/result/ultimate.elf

u2_swonly:
	@$(MAKE) -C tools
	@$(MAKE) -C target/u2/microblaze/mb_lwip
	@$(MAKE) -C target/u2/microblaze/mb_boot
	@$(MAKE) -C target/u2/microblaze/mb_boot_dd
	@$(MAKE) -C target/u2/microblaze/mb_boot_gm
	@$(MAKE) -C target/u2/microblaze/mb_boot2
	@$(MAKE) -C target/u2/microblaze/mb_ultimate
	
nios_bsps:
	@touch software/nios_solo_bsp/Makefile
	@touch software/nios_solo_bsp/public.mk
	@touch software/nios_appl_bsp/Makefile
	@touch software/nios_appl_bsp/public.mk
	@$(MAKE) -C software/nios_solo_bsp
	@$(MAKE) -C software/nios_appl_bsp

u64: app_space_test openapi_check esp32_raw_u64
	@touch software/nios_solo_bsp/Makefile
	@touch software/nios_solo_bsp/public.mk
	@touch software/nios_appl_bsp/Makefile
	@touch software/nios_appl_bsp/public.mk
	@$(MAKE) -C tools
	@$(MAKE) -C software/nios_solo_bsp
	@$(MAKE) -C software/nios_appl_bsp
	@$(MAKE) -C target/libs/nios2/lwip
	@$(MAKE) -C target/u64/nios2/ultimate
	@$(APP_SPACE) measure u64
	@$(MAKE) -C target/u64/nios2/updater
	@cp target/u64/nios2/updater/result/update.app ./update.u64

u64_no_esp:: app_space_test openapi_check
	@touch software/nios_solo_bsp/Makefile
	@touch software/nios_solo_bsp/public.mk
	@touch software/nios_appl_bsp/Makefile
	@touch software/nios_appl_bsp/public.mk
	@$(MAKE) -C tools
	@$(MAKE) -C software/nios_solo_bsp
	@$(MAKE) -C software/nios_appl_bsp
	@$(MAKE) -C target/libs/nios2/lwip
	@$(MAKE) -C target/u64/nios2/ultimate
	@$(APP_SPACE) measure u64
	@$(MAKE) -C target/u64/nios2/updater
	@cp target/u64/nios2/updater/result/update.app ./update.u64

u64_clean:
	@$(MAKE) -C target/u64/nios2/ultimate clean
	@$(MAKE) -C target/u64/nios2/updater clean

# The Ultimate 64 with the RiscV core instead of the Nios II (external/u64_riscv.sof)
u64_riscv: esp32_raw_u64
	@$(MAKE) u64_riscv_no_esp

u64_riscv_no_esp:: app_space_test openapi_check
	@$(MAKE) -C tools
	@$(MAKE) -C target/libs/riscv/lwip
	@$(MAKE) -C target/u64/riscv/ultimate
	@$(APP_SPACE) measure u64_riscv
	@$(MAKE) -C target/u64/riscv/updater
	@cp target/u64/riscv/updater/result/update.app ./update_riscv.u64

u64_riscv_clean:
	@$(MAKE) -C target/u64/riscv/ultimate clean
	@$(MAKE) -C target/u64/riscv/updater clean

# Updaters that change the processor of the Ultimate 64: from the Nios II to the RiscV core, and back
u64_convert: esp32_raw_u64
	@$(MAKE) u64_convert_no_esp

u64_convert_no_esp::
	@$(MAKE) u64_no_esp
	@$(MAKE) u64_riscv_no_esp
	@$(MAKE) -C target/u64/nios2/update_to_riscv
	@cp target/u64/nios2/update_to_riscv/result/update.app ./update_to_riscv.u64
	@$(MAKE) -C target/u64/riscv/reverter
	@cp target/u64/riscv/reverter/result/revert.app ./revert_to_nios.u64

u64_convert_clean:
	@$(MAKE) -C target/u64/nios2/update_to_riscv clean
	@$(MAKE) -C target/u64/riscv/reverter clean

u64ii: app_space_test openapi_check esp32_u64ctrl
	@mkdir -p u64ii
	@$(MAKE) -C tools
	@$(MAKE) -C target/libs/riscv/lwip
	@$(MAKE) -C target/u64ii/riscv/ultimate
	@$(APP_SPACE) measure u64e2_50t
	@$(APP_SPACE) measure u64e2_100t
	@$(MAKE) -C target/u64ii/riscv/factorytest
	@$(MAKE) -C target/u64ii/riscv/update
	@cp target/u64ii/riscv/ultimate/result/ultimate.app u64ii
	@cp target/u64ii/riscv/factorytest/result/factorytest.bin u64ii
	@cp software/u64ctrl/build/bootloader/bootloader.bin u64ii
	@cp software/u64ctrl/build/partition_table/partition-table.bin u64ii
	@cp software/u64ctrl/build/u64ctrl.bin u64ii
	@cp target/u64ii/riscv/update/result/update.app ./update.ue2
	@cp target/u64ii/riscv/update/result/update.cfw ./update.cfw
	@$(MAKE) -C target/u64ii/riscv/update UPDATE_FPGA=50t
	@$(MAKE) -C target/u64ii/riscv/update UPDATE_FPGA=100t
	@cp target/u64ii/riscv/update/result/50t/update.cfw ./recovery_50t.cfw
	@cp target/u64ii/riscv/update/result/100t/update.cfw ./recovery_100t.cfw

u64ii_no_esp:: app_space_test openapi_check
	@mkdir -p u64ii
	@$(MAKE) -C tools
	@$(MAKE) -C target/libs/riscv/lwip
	@$(MAKE) -C target/u64ii/riscv/ultimate
	@$(APP_SPACE) measure u64e2_50t
	@$(APP_SPACE) measure u64e2_100t
	@$(MAKE) -C target/u64ii/riscv/factorytest
	@$(MAKE) -C target/u64ii/riscv/update
	@cp target/u64ii/riscv/ultimate/result/ultimate.app u64ii
	@cp target/u64ii/riscv/factorytest/result/factorytest.bin u64ii
	@cp software/u64ctrl/build/bootloader/bootloader.bin u64ii
	@cp software/u64ctrl/build/partition_table/partition-table.bin u64ii
	@cp software/u64ctrl/build/u64ctrl.bin u64ii
	@cp target/u64ii/riscv/update/result/update.app ./update.ue2
	@cp target/u64ii/riscv/update/result/update.cfw ./update.cfw
	@$(MAKE) -C target/u64ii/riscv/update UPDATE_FPGA=50t
	@$(MAKE) -C target/u64ii/riscv/update UPDATE_FPGA=100t
	@cp target/u64ii/riscv/update/result/50t/update.cfw ./recovery_50t.cfw
	@cp target/u64ii/riscv/update/result/100t/update.cfw ./recovery_100t.cfw

u2pl: app_space_test openapi_check esp32_raw_c3
	@$(MAKE) -C tools
	@$(MAKE) -C target/libs/riscv/lwip
	@$(MAKE) -C target/u2plus_L/rvlite/bootloader
	@$(MAKE) -C target/fpga/u2plus_ecp5
	@$(MAKE) -C target/u2plus_L/riscv/ultimate
	@$(APP_SPACE) measure u2pl
	@$(MAKE) -C target/u2plus_L/riscv/updater
	@cp target/u2plus_L/riscv/updater/result/update.app ./update.u2l

u2pl_no_esp:: app_space_test openapi_check
	@$(MAKE) -C tools
	@$(MAKE) -C target/libs/riscv/lwip
	@$(MAKE) -C target/u2plus_L/rvlite/bootloader
	@$(MAKE) -C target/fpga/u2plus_ecp5
	@$(MAKE) -C target/u2plus_L/riscv/ultimate
	@$(APP_SPACE) measure u2pl
	@$(MAKE) -C target/u2plus_L/riscv/updater
	@cp target/u2plus_L/riscv/updater/result/update.app ./update.u2l

u2pl_swonly: app_space_test openapi_check
	@$(MAKE) -C tools
	@$(MAKE) -C target/libs/riscv/lwip
	@$(MAKE) -C target/u2plus_L/riscv/ultimate
	@$(APP_SPACE) measure u2pl
	@$(MAKE) -C target/u2plus_L/riscv/updater
	@cp target/u2plus_L/riscv/updater/result/update.app ./update.u2l

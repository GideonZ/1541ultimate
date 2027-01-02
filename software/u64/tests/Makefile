# Host test of the SID player auto configuration of the Ultimate 64 (software/u64/u64_config.cc):
# the mapping of the SIDs of a tune onto the SID sockets and the UltiSIDs (planSidMapping, with
# the muted UltiSIDs that follow the sockets for the case LEDs in planLedMirror), the SID
# channels of the mixer for the tune (U64Config :: applyTuneMixer), the names of the SID chips
# for the player (U64Config :: SidChipNames), the socket that plays the FM OPL sound
# (U64Config :: IsFmSocket) and the pause mode (U64Config :: SidPauseMode). Also what applying
# the plan does (U64Config :: SidAutoConfig and SidAutoConfigCheck): the address registers, the
# models of the smart chips and UltiSIDs, the range split and the mixer, and pausing the tune
# (U64Config :: PauseTune) next to the mute of the freezer (u64_mute_sids, u64_unmute_sids)
# through the mixer settings (U64Config :: setMixer), and the drive and tape channels of both
# mixers that stay closed while the SID player starts and plays a tune (U64Config :: SidTuneState,
# tuneReset and setSpeakerMixer).
# sid_device_test.cpp: what the SID chip drivers tell about a dual-SID chip (HasSecondSid of
# sid_device_sidkick.cc and sid_device_fpgasid.cc), how the FPGASID driver sets the model of its
# second SID (SetSecondSidType), and the version check of the SIDKick Pico firmware (isU64Build).
# sidkick_mode_test.cpp: the emulation mode and the SID2 type of a SIDKick (Pico and Teensy),
# with all of sid_device_sidkick.cc against a model of the chip's configuration registers and
# the stand-ins in stub/.
#
# The code is cut out of u64_config.cc as it is, with the constants and tables it uses, and built
# against the stand-ins of sid_plan_env.h: a U64Config with only the members that code uses, the
# SID chip drivers replaced by what the test sets, a ConfigStore with the settings the test sets,
# and the mixer and SID address registers as variables.
# No hardware needed.
#
#   make          build and run
#
CXX ?= g++
SW := ../..
SRC := ../u64_config.cc
HDR := ../u64_config.h
EXTRACT := $(SW)/io/wifi/tests/extract.awk
HOST_TEST := $(SW)/io/usb/tests
OUT := output

CXXFLAGS := -std=c++14 -g -O0 -Wall -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable \
	-Wno-format -I. -I$(OUT) -I$(SW)/io/audio

# Prints the function $(1) of $(SRC), given as written in the source (~ for a blank), and stops
# when it is not there
extract = out=$$(awk -v f="$(subst ~, ,$(1))" -f $(EXTRACT) $(SRC) | tr -d '\r'); \
	[ -n "$$out" ] || { echo "sid_plan_test: $(subst ~, ,$(1)) not found in $(SRC)" >&2; exit 1; }; printf '%s\n' "$$out"

# The same for the function $(1) of the file $(2)
extract_in = out=$$(awk -v f="$(subst ~, ,$(1))" -f $(EXTRACT) $(2) | tr -d '\r'); \
	[ -n "$$out" ] || { echo "sid_device_test: $(subst ~, ,$(1)) not found in $(2)" >&2; exit 1; }; printf '%s\n' "$$out"

# Prints the lines of $(2) from the one matching $(1) up to the one matching $(3), and stops
# when there are none
cut = out=$$(awk '/$(1)/{f=1} f{print} f && /$(3)/{exit}' $(2) | tr -d '\r'); \
	[ -n "$$out" ] || { echo "sid_plan_test: $(1) not found in $(2)" >&2; exit 1; }; printf '%s\n' "$$out"

.PHONY: all run clean
all: run

# the types of the plan, from u64_config.h
$(OUT)/sid_plan_types.inc: Makefile $(HDR)
	@mkdir -p $(OUT)
	@{ $(call cut,^#define SID_UNITS,$(HDR),^} t_sid_plan;); } > $@.tmp
	@mv $@.tmp $@

# the members of U64Config that hold the state of the tune, from u64_config.h
$(OUT)/sid_tune_members.inc: Makefile $(HDR)
	@mkdir -p $(OUT)
	@{ $(call cut,^    uint8_t autoSocketModel,$(HDR),^    bool autoLedMirror); \
	   $(call cut,^    .. The SID channels of the mixer that the SID player,$(HDR),^    \} tuneMixer;); } > $@.tmp
	@mv $@.tmp $@

# the code under test, from u64_config.cc
$(OUT)/sid_plan_code.inc: Makefile $(SRC) $(EXTRACT)
	@mkdir -p $(OUT)
	@{ grep -E '^#define (CFG_|SID_TYPE_|UNMAPPED_)' $(SRC) | tr -d '\r'; \
	   $(call cut,^uint8_t u64_sid_offsets,$(SRC),};); \
	   $(call cut,^static const char \*pannings,$(SRC),^static const uint8_t split_bits); \
	   $(call cut,^const char \*sid_split,$(SRC),^const char \*sid_split); \
	   $(call cut,^U64Config \*u64_configurator,$(SRC),^U64Config \*u64_configurator); \
	   $(call cut,^static bool u64_tune_paused,$(SRC),^static bool u64_tune_paused); \
	   $(call cut,^static int u64_tune_state,$(SRC),^#define MIXER_TAPE_WRITE_CHANNEL); \
	   $(call extract,tune_closes_drive_or_tape_channel); \
	   $(call extract,tune_closes_sid_channels); \
	   $(call cut,^static bool u64_sids_muted,$(SRC),^#define MIXER_SID_CHANNELS); \
	   $(call extract,u64_mute_sids); \
	   $(call extract,u64_unmute_sids); \
	   $(call extract,U64Config~::~setMixer); \
	   $(call extract,U64Config~::~setSpeakerMixer); \
	   $(call extract,U64Config~::~get_sid_addresses); \
	   $(call extract,U64Config~::~fix_splits); \
	   $(call extract,U64Config~::~IsFmSocket); } > $@.tmp
	@# in two commands: make on Windows cuts a command line at 8191 characters
	@{ $(call cut,^#define SID_BIT,$(SRC),^#define SID_SCORE_PANNING); \
	   $(call extract,getUnitPanning); \
	   $(call extract,getPanningScore); \
	   $(call extract,getSidUnits); \
	   $(call extract,getUltiSidType); \
	   $(call extract,planSidMapping); \
	   $(call extract,planLedMirror); \
	   $(call extract,U64Config~::~getSocketPairBit); \
	   $(call extract,U64Config~::~planSids); \
	   $(call extract,U64Config~::~SetMixerAutoSid); \
	   $(call extract,U64Config~::~applyTuneMixer); \
	   $(call extract,U64Config~::~PauseTune); \
	   $(call extract,U64Config~::~tuneReset); \
	   $(call extract,U64Config~::~SidTuneState); \
	   $(call extract,U64Config~::~unmapAllSids); \
	   $(call extract,U64Config~::~SidAutoConfig); \
	   $(call extract,U64Config~::~SidAutoConfigCheck); \
	   $(call extract,U64Config~::~SidPauseMode); \
	   $(call extract,socketChipName); \
	   $(call extract,setChipName); \
	   $(call extract,U64Config~::~SidChipNames); } >> $@.tmp
	@mv $@.tmp $@

$(OUT)/sid_plan_test: sid_plan_test.cpp sid_plan_env.h $(OUT)/sid_plan_types.inc $(OUT)/sid_tune_members.inc \
		$(OUT)/sid_plan_code.inc $(SW)/io/audio/sid_config.h $(HOST_TEST)/host_test_main.cpp
	$(CXX) $(CXXFLAGS) -o $@ sid_plan_test.cpp $(HOST_TEST)/host_test_main.cpp

# the parts of the SID chip drivers for a dual-SID chip; the register pointer becomes the log
# of sid_device_env.h, and the code doesn't compile when that line is not there as it is
SIDKICK := ../sid_device_sidkick.cc
FPGASID := ../sid_device_fpgasid.cc
REGISTER_LOG := sed 's/^    volatile uint8_t \*base = pre();/    RegisterLog \&base = pre();/'

$(OUT)/sid_device_code.inc: Makefile $(SIDKICK) $(FPGASID) $(EXTRACT)
	@mkdir -p $(OUT)
	@{ grep -E '^#define (SID_TYPE_|CFG_SID2_TYPE)' $(SIDKICK) | tr -d '\r'; \
	   grep -E '^#define CFG_FPGASID_MODE' $(FPGASID) | tr -d '\r'; \
	   $(call extract_in,isU64Build,$(SIDKICK)); \
	   $(call extract_in,SidDeviceSidKick~::~HasSecondSid,$(SIDKICK)); \
\
	   $(call extract_in,SidDeviceFpgaSid~::~HasSecondSid,$(FPGASID)); \
	   $(call extract_in,SidDeviceFpgaSid~::~SetSecondSidType,$(FPGASID)) | $(REGISTER_LOG); } > $@.tmp
	@mv $@.tmp $@

$(OUT)/sid_device_test: sid_device_test.cpp sid_device_env.h $(OUT)/sid_device_code.inc $(HOST_TEST)/host_test_main.cpp
	$(CXX) $(CXXFLAGS) -o $@ sid_device_test.cpp $(HOST_TEST)/host_test_main.cpp

$(OUT)/sidkick_mode_test: sidkick_mode_test.cpp $(SIDKICK) ../sid_device_sidkick.h $(wildcard stub/*.h)
	@mkdir -p $(OUT)
	$(CXX) -std=c++14 -g -Wall -Istub -I.. -o $@ sidkick_mode_test.cpp

run: $(OUT)/sid_plan_test $(OUT)/sid_device_test $(OUT)/sidkick_mode_test
	@echo "sid_plan_test:"; $(OUT)/sid_plan_test > $(OUT)/sid_plan_test.log && tail -1 $(OUT)/sid_plan_test.log
	@echo "sid_device_test:"; $(OUT)/sid_device_test > $(OUT)/sid_device_test.log && tail -1 $(OUT)/sid_device_test.log
	@echo "sidkick_mode_test:"; $(OUT)/sidkick_mode_test > $(OUT)/sidkick_mode_test.log && tail -1 $(OUT)/sidkick_mode_test.log

clean:
	@rm -rf $(OUT)

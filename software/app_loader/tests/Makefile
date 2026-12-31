# Host tests of the app loader. No hardware needed.
#
#   make          build and run
#
CXX ?= g++
SW := ../..
BUILD := build
HOST_TEST := $(SW)/io/usb/tests
CXXFLAGS := -std=c++14 -g -Wall -Wno-format -I.. -I$(SW)/api -I$(SW)/components -I$(SW)/system \
	-I$(SW)/io/stream -I$(HOST_TEST)
JSON_SRC := $(SW)/api/json.cc $(SW)/components/mystring.cc $(SW)/components/pattern.cc $(SW)/system/small_printf.cc

.PHONY: all format resources image registry c64 packer clean
all: format resources image registry c64 packer

$(BUILD)/format_test: app_format_test.cpp ../app_header.cc ../app_manifest.cc ../app_header.h ../app_manifest.h \
		../app_format.h
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) app_format_test.cpp ../app_header.cc ../app_manifest.cc $(JSON_SRC) \
		$(HOST_TEST)/host_test_main.cpp -lpthread -o $@

format: $(BUILD)/format_test
	./$(BUILD)/format_test

$(BUILD)/resources_test: app_resources_test.cpp ../app_resources.cc ../app_resources.h ../app_api.h stubs/filemanager.h
	@mkdir -p $(BUILD)
	$(CXX) -Istubs $(CXXFLAGS) app_resources_test.cpp ../app_resources.cc $(HOST_TEST)/host_test_main.cpp -o $@

resources: $(BUILD)/resources_test
	./$(BUILD)/resources_test

$(BUILD)/image_test: app_image_test.cpp ../app_image.cc ../app_header.cc ../app_manifest.cc ../app_image.h \
		../app_format.h stubs/filemanager.h
	@mkdir -p $(BUILD)
	$(CXX) -Istubs $(CXXFLAGS) app_image_test.cpp ../app_image.cc ../app_header.cc ../app_manifest.cc $(JSON_SRC) \
		$(HOST_TEST)/host_test_main.cpp -lpthread -o $@

image: $(BUILD)/image_test
	./$(BUILD)/image_test

$(BUILD)/registry_test: app_registry_test.cpp ../app_registry.cc ../app_manifest.cc ../app_registry.h \
		../app_manifest.h stubs/filemanager.h
	@mkdir -p $(BUILD)
	$(CXX) -Istubs $(CXXFLAGS) -I$(SW)/infra app_registry_test.cpp ../app_registry.cc ../app_manifest.cc $(JSON_SRC) \
		$(HOST_TEST)/host_test_main.cpp -lpthread -o $@

registry: $(BUILD)/registry_test
	./$(BUILD)/registry_test

$(BUILD)/c64_test: app_c64_test.cpp ../app_c64.cc ../app_c64.h ../app_api.h c64stubs/c64.h c64stubs/u64.h
	@mkdir -p $(BUILD)
	$(CXX) -Ic64stubs $(CXXFLAGS) app_c64_test.cpp ../app_c64.cc $(HOST_TEST)/host_test_main.cpp -o $@

c64: $(BUILD)/c64_test
	./$(BUILD)/c64_test

packer:
	python3 mk_u2a_test.py

clean:
	rm -rf $(BUILD)

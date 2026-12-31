# Host test of UserInterface::postMessage / getMessage (userinterface.cc). The two
# functions are cut out of userinterface.cc as they are (io/wifi/tests/extract.awk) and
# built against a real bounded queue (message_queue_env.h), because the stand-ins of the
# other host suites ignore xQueueSend's result and so hide a lost message.
#
# Host test of ConfigIO::S_load_associated_config / _usr (configio.cc), cut out the same
# way and built with the real set_extension (components/pattern.cc).
#
# Host test of ContextMenu::perform_quick_seek / select_item (context_menu.cc), cut out
# the same way: greyed-out items stay out of reach.
#
#   make          build and run
#   make leak     the same under AddressSanitizer with leak detection
CXX ?= g++
SW := ../..
EXTRACT := $(SW)/io/wifi/tests/extract.awk
CXXFLAGS := -std=c++14 -g -O0 -I. -I$(SW)/components -I$(SW)/io/usb/tests

all: output/post_message.cc output/associated_config.cc output/menu_disabled.cc
	$(CXX) $(CXXFLAGS) message_queue_test.cpp $(SW)/components/mystring.cc $(SW)/io/usb/tests/host_test_main.cpp -lpthread -o output/messageQueueTest && ./output/messageQueueTest
	$(CXX) $(CXXFLAGS) associated_config_test.cpp $(SW)/components/mystring.cc $(SW)/components/pattern.cc $(SW)/io/usb/tests/host_test_main.cpp -o output/associatedConfigTest && ./output/associatedConfigTest
	$(CXX) $(CXXFLAGS) menu_disabled_test.cpp $(SW)/components/mystring.cc $(SW)/components/pattern.cc $(SW)/io/usb/tests/host_test_main.cpp -o output/menuDisabledTest && ./output/menuDisabledTest

leak: output/post_message.cc
	$(CXX) $(CXXFLAGS) -fsanitize=address -fno-omit-frame-pointer message_queue_test.cpp $(SW)/components/mystring.cc $(SW)/io/usb/tests/host_test_main.cpp -lpthread -o output/messageQueueLeakTest && ASAN_OPTIONS=detect_leaks=1 ./output/messageQueueLeakTest

output/post_message.cc: $(SW)/userinterface/userinterface.cc $(EXTRACT)
	@mkdir -p output
	{ for f in postMessage getMessage; do awk -v f="$$f" -f $(EXTRACT) $(SW)/userinterface/userinterface.cc; done; } | tr -d '\r' > $@
	@test `grep -c "UserInterface" $@` -eq 2 || { echo "extraction failed"; exit 1; }

output/associated_config.cc: $(SW)/userinterface/configio.cc $(EXTRACT)
	@mkdir -p output
	{ for f in S_load_associated_config S_load_associated_config_usr; do awk -v f="$$f" -f $(EXTRACT) $(SW)/userinterface/configio.cc; done; } | tr -d '\r' > $@
	@test `grep -c "ConfigIO ::" $@` -eq 2 || { echo "extraction failed"; exit 1; }

output/menu_disabled.cc: $(SW)/userinterface/context_menu.cc $(EXTRACT)
	@mkdir -p output
	{ for f in perform_quick_seek select_item; do awk -v f="$$f" -f $(EXTRACT) $(SW)/userinterface/context_menu.cc; done; } | tr -d '\r' > $@
	@test `grep -c "ContextMenu ::" $@` -eq 2 || { echo "extraction failed"; exit 1; }

clean:
	rm -rf output

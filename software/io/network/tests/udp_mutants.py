#!/usr/bin/env python3
"""Mutants of SEND_TO, RECV_FROM and SET_PEER: each one must turn network_target_test's
udp-peer case RED.

For each mutant: copy network_target.cc to a scratch directory, apply the one patch, build
the test against that copy (the Makefile's network-target recipe, through NETWORK_TARGET_SRC)
and run only the udp-peer case, which has to fail. The unpatched copy is built and run the
same way first and must pass, so that a RED cannot come from a test that never passes. The
tree is not modified. Needs what `make network-target` needs (g++ on Linux).

    python3 udp_mutants.py            every mutant
    python3 udp_mutants.py M-2 M-7    the named ones
"""

import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.path.join(HERE, "..", "network_target.cc")

# (name, what it breaks, old text, new text): network_target.cc's text with LF line ends.
MUTANTS = [
    ("M-1", "SEND_TO accepts any socket the target owns, a stream among them",
     "    if (!is_udp_handle(command) || (command->length < NET_SEND_TO_HEADER) ||",
     "    if (!owns_socket(command->message[2]) || (command->length < NET_SEND_TO_HEADER) ||"),
    ("M-2", "RECV_FROM swaps the source address and port",
     "    memcpy(&data_message.message[2], &from.sin_addr.s_addr, 4);\n"
     "    data_message.message[6] = port & 0xFF;\n"
     "    data_message.message[7] = port >> 8;\n",
     "    memcpy(&data_message.message[4], &from.sin_addr.s_addr, 4);\n"
     "    data_message.message[2] = port & 0xFF;\n"
     "    data_message.message[3] = port >> 8;\n"),
    ("M-3", "RECV_FROM's first block carries READ_SOCKET's 893 payload bytes, not 887",
     "    int first_block = NET_MAX_REPLY_BLOCK - header_length;\n",
     "    int first_block = NET_MAX_REPLY_BLOCK - 2;\n"),
    ("M-4", "SET_PEER 0/0 does not disconnect, so the remote filter stays",
     "    int ret = connect(socketnr, (struct sockaddr *)&addr, sizeof(addr));\n    if (ret < 0) {\n        int error",
     "    int ret = no_address ? 0 : connect(socketnr, (struct sockaddr *)&addr, sizeof(addr));\n    if (ret < 0) {\n        int error"),
    ("M-5", "SET_PEER to an address does not clear receive-only",
     "    set_receive_only(socketnr, no_address);\n",
     "    if (no_address) set_receive_only(socketnr, true);\n"),
    ("M-6", "an empty RECV_FROM answers with source bytes after FF FF",
     "        data_message.length = 2;\n        data_message.message[0] = 0xFF;\n",
     "        data_message.length = 8;\n        data_message.message[0] = 0xFF;\n"),
    ("M-7", "RECV_FROM has no option byte: six bytes are a layout error",
     "((command->length != 5) && (command->length != 6)) ||",
     "(command->length != 5) ||"),
    ("M-8", "RECV_FROM takes the option byte and waits all the same",
     "(command->length == 6) ? MSG_DONTWAIT : 0);",
     "0);"),
    ("M-9", "RECV_FROM takes any option byte as no-wait",
     " || ((command->length == 6) && (command->message[5] != 0))) {",
     ") {"),
    ("M-10", "the UDP commands reach a socket the firmware opened for itself",
     "return (command->length >= 3) && owns_socket(command->message[2]) && is_datagram_socket(command->message[2]);",
     "return (command->length >= 3) && is_datagram_socket(command->message[2]);"),
    ("M-11", "SEND_TO's port-0 check looks at the low byte only",
     "if (any || broadcast || ((dest[4] | dest[5]) == 0)) {",
     "if (any || broadcast || (dest[4] == 0)) {"),
    ("M-12", "SEND_TO's broadcast check looks at the first octet only",
     "bool broadcast = (dest[0] & dest[1] & dest[2] & dest[3]) == 0xFF;",
     "bool broadcast = dest[0] == 0xFF;"),
    ("M-13", "SEND_TO's any-address check looks at the last octet only",
     "bool any = (dest[0] | dest[1] | dest[2] | dest[3]) == 0;",
     "bool any = dest[3] == 0;"),
    ("M-14", "a refused SET_PEER leaves the old peer connected",
     "        addr.sin_family = AF_UNSPEC;\n        connect(socketnr, (struct sockaddr *)&addr, sizeof(addr));\n        set_receive_only",
     "        set_receive_only"),
    ("M-15", "RECV_FROM accepts the no-reply bit, and so loses the datagram",
     "        (command->message[0] & CMD_IF_NO_REPLY)) {\n        *status = &c_status_invalid_params;\n        return;\n    }\n    uint8_t socketnr = command->message[2];\n    int length = int(command->message[3])",
     "        false) {\n        *status = &c_status_invalid_params;\n        return;\n    }\n    uint8_t socketnr = command->message[2];\n    int length = int(command->message[3])"),
    ("M-16", "SET_PEER takes a half-zero peer (port with no address)",
     "    if (no_address != no_port) {\n",
     "    if (false) {\n"),
]


def build_and_run(source_text, work):
    path = os.path.join(work, "network_target.cc")
    with open(path, "wb") as f:
        f.write(source_text.encode())
    # the tree's header and the mutant's source: a quoted include finds the header through -I..
    out = os.path.join(work, "out")
    r = subprocess.run(["make", "-C", HERE, "network-target", "OUTPUT_DIR=" + out, "NETWORK_TARGET_CASE=udp-peer",
                        "NETWORK_TARGET_SRC=" + path],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return r.returncode, r.stdout


def main():
    with open(SOURCE, "rb") as f:
        text = f.read().decode().replace("\r\n", "\n")
    wanted = sys.argv[1:]
    todo = [m for m in MUTANTS if not wanted or m[0] in wanted]
    bad = 0
    with tempfile.TemporaryDirectory() as work:
        code, out = build_and_run(text, work)
        if code != 0:
            print("the unpatched source does not pass:\n" + out[-2000:])
            return 2
        print("unpatched: GREEN")
        for name, what, old, new in todo:
            if text.count(old) != 1:
                print("%s: the text to patch occurs %d times: %s" % (name, text.count(old), what))
                bad += 1
                continue
            code, out = build_and_run(text.replace(old, new), work)
            fails = [l for l in out.splitlines() if l.startswith("FAIL")]
            if code == 0:
                print("%s: SURVIVED  %s" % (name, what))
                bad += 1
            else:
                print("%s: killed (%d FAIL lines; first: %s)  %s" % (name, len(fails), fails[0] if fails else "build or crash", what))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

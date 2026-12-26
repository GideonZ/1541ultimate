# The red models of the rxwait fix (make isr-red): sed expressions that turn a module's handler into a model of it before the fix
ISR_RED_FIXES += rxdrop rxfree rxreply
#   rxdrop   a frame that finds no free buffer is read and thrown away (the handler before the fix)
#   rxfree   a buffer that a task returns does not resume reception
#   rxreply  an RX buffer that leaves as a reply does not resume reception
LEGACY_ISR_rxdrop  := -e 's/p_uart->rx_waiting = true;.*/continue;/'
LEGACY_ISR_rxfree  := -e 's/if (obj->rx_waiting) {/if (0) {/'
LEGACY_ISR_rxreply := -e 's/if (p_uart->rx_waiting) { \/\/ a reply.*/if (0) {/'

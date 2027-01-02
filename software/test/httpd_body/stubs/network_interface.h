// What the headers of the file browser and api/routes.cc want of the network, without lwIP
#ifndef NETWORK_INTERFACE_H
#define NETWORK_INTERFACE_H
#include <stdint.h>
class Browsable;
template <class T> class IndexedList;
class NetworkInterface
{
public:
    static int getNumberOfInterfaces(void) { return 0; }
    static NetworkInterface *getInterface(int i) { return 0; }
    static bool DoWeHaveLink(void) { return false; }
    bool is_wireless(void) { return false; }
    void getMacAddr(uint8_t *mac) { }
    const char *identify(void) { return ""; }
    void getDisplayString(int index, char *buffer, int width) { }
    void getSubItems(Browsable *parent, IndexedList<Browsable *> &list, int &error) { }
    template <class T> void fetch_context_items(T &list) { }
};
#endif

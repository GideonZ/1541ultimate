#ifndef WIFI_PROVIDER_LINK_H
#define WIFI_PROVIDER_LINK_H

#include "timers.h"
#include "provider_lifecycle.h"

// The state of the TLS provider link, kept out of class WiFi on purpose.
//
// Include this file from wifi.cc only (the host tests of wifi.cc include it too). It holds
// a 64-bit member (ProviderLifecycle::serial), and epstruct.h leaves #pragma pack(4) in
// force for the translation units that include the lwIP headers first: such a unit lays a
// 64-bit member out differently from one that does not. As a member of WiFi it moved
// WiFi::state by 8 bytes between wifi.cc and network_esp32.cc. Here only one translation
// unit sees it, and everyone else reaches it through the WiFi methods.
struct WifiProviderLink {
    ProviderLifecycle lifecycle;
    TimerHandle_t timer;
    bool monitor_enabled;
#if U64 == 2
    ProviderManagerUart *manager;
#endif
};

static WifiProviderLink provider_link;

#endif

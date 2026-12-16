#ifndef APPLET_CONFIG_H
#define APPLET_CONFIG_H

/**
 * @file applet_config.h
 * @brief Build-time selection of the optional firmware-resident applets.
 *
 * CMake maps the STORE_SUPPORT and SITE_SUPPORT options to -D...=1/0 for the
 * firmware; the defaults below apply when the header is used outside appcore.
 * Disabled applets are not linked and not registered in the module loader, so
 * autostart and the console list simply do not contain them.
 *
 * The site is served from files already present in /flash/site/, so the upload
 * and format endpoints (store) stay out of the image unless requested. The same
 * applies to the RPC applet and the MQTT transport: CoAP is the default link to
 * the platform, and both extras are only linked on demand.
 */

#ifndef STORE_SUPPORT
#define STORE_SUPPORT 0
#endif

#ifndef RPC_SUPPORT
#define RPC_SUPPORT 1
#endif

#ifndef MQTT_SUPPORT
#define MQTT_SUPPORT 0
#endif

#ifndef SITE_SUPPORT
#define SITE_SUPPORT 1
#endif

#endif // APPLET_CONFIG_H

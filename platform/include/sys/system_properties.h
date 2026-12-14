#ifndef _CAPK_SYS_SYSTEM_PROPERTIES_H
#define _CAPK_SYS_SYSTEM_PROPERTIES_H
/* system properties (getprop/setprop). __system_property_get copies NAME's value into value
   (PROP_VALUE_MAX bytes) and returns its length, 0 if it is unset. */
#define PROP_VALUE_MAX 92
int __system_property_get(const char *name, char *value);
#endif

#ifndef _CAPK_IFADDRS_H
#define _CAPK_IFADDRS_H
/* The phone's own network addresses, as a list: getifaddrs, then freeifaddrs. */
#include <sys/socket.h>
struct ifaddrs {
    struct ifaddrs *ifa_next;
    char *ifa_name;                 /* "wlan0" */
    unsigned int ifa_flags;
    struct sockaddr *ifa_addr;      /* may be NULL */
    struct sockaddr *ifa_netmask;
    struct sockaddr *ifa_dstaddr;
    void *ifa_data;
};
int getifaddrs(struct ifaddrs **list);
void freeifaddrs(struct ifaddrs *list);
#endif

#ifndef _CAPK_ARPA_INET_H
#define _CAPK_ARPA_INET_H
#include <netinet/in.h>
/* text <-> binary addresses: inet_pton returns 1, or 0 if src is not an address of that family */
int inet_pton(int family, const char *src, void *dst);
const char *inet_ntop(int family, const void *src, char *dst, socklen_t size);
#endif

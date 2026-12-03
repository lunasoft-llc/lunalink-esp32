/* Stub of lwIP netdb.h: the BSD style resolver names the port uses. NOT lwIP. */
#ifndef STUB_LWIP_NETDB_H
#define STUB_LWIP_NETDB_H
#include "lwip/sockets.h"
struct addrinfo {
    int ai_flags, ai_family, ai_socktype, ai_protocol;
    socklen_t ai_addrlen;
    struct sockaddr *ai_addr;
    char *ai_canonname;
    struct addrinfo *ai_next;
};
int lwip_getaddrinfo(const char *nodename, const char *servname, const struct addrinfo *hints, struct addrinfo **res);
void lwip_freeaddrinfo(struct addrinfo *ai);
#endif

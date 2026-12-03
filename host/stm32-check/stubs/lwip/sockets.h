/* Stub of lwIP sockets.h: the subset the port uses, with the lwip_ names. NOT lwIP. */
#ifndef STUB_LWIP_SOCKETS_H
#define STUB_LWIP_SOCKETS_H
#include <stddef.h>
#include <stdint.h>
#include <sys/select.h>   /* fd_set, FD_*, struct timeval: lwIP uses the C library ones (LWIP_TIMEVAL_PRIVATE=0) */
#include <sys/time.h>
typedef uint32_t socklen_t;
struct sockaddr { uint8_t sa_len, sa_family; char sa_data[14]; };
#define AF_INET 2
#define SOCK_STREAM 1
#define IPPROTO_TCP 6
#define TCP_NODELAY 1
#define SOL_SOCKET 0xfff
#define SO_ERROR 0x1007
#define SO_SNDTIMEO 0x1005
#define F_GETFL 3
#define F_SETFL 4
#define O_NONBLOCK 1
int lwip_socket(int domain, int type, int protocol);
int lwip_connect(int s, const struct sockaddr *name, socklen_t namelen);
int lwip_close(int s);
int lwip_send(int s, const void *dataptr, size_t size, int flags);
int lwip_recv(int s, void *mem, size_t len, int flags);
int lwip_select(int maxfdp1, fd_set *readset, fd_set *writeset, fd_set *exceptset, struct timeval *timeout);
int lwip_setsockopt(int s, int level, int optname, const void *optval, socklen_t optlen);
int lwip_getsockopt(int s, int level, int optname, void *optval, socklen_t *optlen);
int lwip_fcntl(int s, int cmd, int val);
#endif

#ifndef LL_HOST_PORT_H
#define LL_HOST_PORT_H

#include "lunalink/ll_port.h"

/* Host (POSIX) implementations of the LunaLink port interfaces, used by demo_host. */
ll_transport_t ll_host_socket_transport(void);
ll_clock_t ll_host_clock(void);
ll_seq_store_t ll_host_seq_store(const char *path);
ll_cmd_store_t ll_host_cmd_store(const char *path);

#endif

#ifndef P2P_H
#define P2P_H

#include "common.h"

int p2p_open_server(const char *peerport);

void p2p_handle_incoming(int listen_fd);

void handle_get(int fd, struct addrinfo *res, const char *ds_ip, const char *ds_port,
                Session *session);

#endif

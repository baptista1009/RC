#ifndef NET_H
#define NET_H

#include <netdb.h>
#include <sys/types.h>

int establish_connection(const char *ds_ip, const char *ds_port, struct addrinfo **res);

ssize_t send_request(int fd, struct addrinfo *res, const char *msg, char *buffer, int buffer_size);

int tcp_request(const char *ip, const char *port, const char *msg, char *buffer, int buffer_size);

int write_all(int fd, const void *buf, size_t len);

int read_word(int fd, char *buf, size_t max);

int tcp_connect(const char *ip, const char *port);


#endif
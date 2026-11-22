#ifndef NET_H
#define NET_H

#include <netdb.h>
#include <sys/types.h>

/* Cria o socket UDP e resolve o endereco do DS. Devolve fd ou -1. */
int establish_connection(const char *ds_ip, const char *ds_port, struct addrinfo **res);

/* Envia msg ao DS e espera resposta (timeout 5s). Devolve n bytes ou -1. */
ssize_t send_request(int fd, struct addrinfo *res, const char *msg, char *buffer, int buffer_size);

/* Faz um pedido TCP completo: liga, envia, lê a resposta, fecha. 
Ao contrário do UDP (um socket aberto para toda a sessão), aqui cria-se
 uma ligação por pedido */
int tcp_request(const char *ip, const char *port, const char *msg, char *buffer, int buffer_size);

/* Escreve exatamente len bytes: write() pode escrever menos do que pedido. */
int write_all(int fd, const void *buf, size_t len);

/* Le uma palavra terminada por ' ' ou '\n' e devolve o delimitador encontrado (' ' ou '\n'),
ou -1 em erro, timeout, EOF ou palavra demasiado longa. buf fica sempre terminado com '\0'. */
int read_word(int fd, char *buf, size_t max);

/* Abre uma ligacao TCP com timeouts de 5s. Devolve o fd ou -1.
Não é usado para o servidor, o servidor espera ligações e o tcp_connect é quem as inicia. */
int tcp_connect(const char *ip, const char *port);


#endif
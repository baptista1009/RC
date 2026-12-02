#ifndef P2P_H
#define P2P_H

#include "common.h"

/* Cria o socket TCP de escuta (servidor de peer) no porto peerport.
   Devolve o fd ou -1 em erro. */
int p2p_open_server(const char *peerport);

/* Chamado quando o select() indica que ha uma ligacao pendente no socket
   de escuta: faz accept() e serve o pedido GET num processo filho (fork),
   para o programa principal continuar a aceitar comandos do teclado. */
void p2p_handle_incoming(int listen_fd);

/* Comando "get filename [UID]":
   1. sem UID: pede ao DS (TCP, VRS) a lista de peers e tenta os disponiveis (AVL);
   2. para cada peer: WHR filename UID (UDP) para obter IP e porto;
   3. liga-se ao peer (TCP), envia GET e guarda o ficheiro recebido. */
void handle_get(int fd, struct addrinfo *res, const char *ds_ip, const char *ds_port,
                Session *session);

#endif

#include <sys/select.h>
#include "common.h"
#include "args.h"
#include "net.h"
#include "auth.h"
#include "resources.h"
#include "p2p.h"

volatile sig_atomic_t g_interrupted = 0;

/* O handler so marca o pedido de saida: printf/exit/close nao sao seguros
   dentro de um handler de sinal. O ciclo principal trata do resto. */
static void handle_sigint(int sig) {
    (void)sig;
    g_interrupted = 1;
}

/* Executa um comando escrito pelo utilizador. Devolve 1 se for para sair. */
static int process_command(char *line, int fd, struct addrinfo *res, Session *session,
                           char *peerport, const char *ds_ip, const char *ds_port) {
    char *command = strtok(line, " \t");
    if (command == NULL) return 0;

    if (strcmp(command, "login") == 0)            handle_login(fd, res, session, peerport);
    else if (strcmp(command, "logout") == 0)      handle_logout(fd, res, session);
    else if (strcmp(command, "unregister") == 0)  handle_unregister(fd, res, session);
    else if (strcmp(command, "publish") == 0)     handle_publish(fd, res, session);
    else if (strcmp(command, "remove") == 0)      handle_remove(fd, res, session);
    else if (strcmp(command, "list") == 0)        handle_list(fd, res);
    else if (strcmp(command, "versions") == 0)    handle_versions(ds_ip, ds_port);
    else if (strcmp(command, "get") == 0)         handle_get(fd, res, ds_ip, ds_port, session);
    else if (strcmp(command, "exit") == 0) {
        if (handle_exit(session)) return 1;
    }
    else printf("Unknown command: %s\n", command);
    printf("\n");   // Para ser melhor visualmente a distinção dos comandos
    fflush(stdout);
    return 0;
}

int main(int argc, char *argv[]) {
    char *peerport = NULL;
    char *ds_ip = DEFAULT_DS_IP;
    char *ds_port = DEFAULT_DS_PORT;

    process_arguments(argc, argv, &peerport, &ds_ip, &ds_port);

    struct addrinfo *res = NULL;
    int fd = establish_connection(ds_ip, ds_port, &res);
    if (fd == -1) exit(EXIT_FAILURE);

    /* servidor TCP de peer: aceita pedidos GET de outros utilizadores */
    int listen_fd = p2p_open_server(peerport);
    if (listen_fd == -1) {
        fprintf(stderr, "Error: could not open the peer TCP server on port %s.\n", peerport);
        freeaddrinfo(res); close(fd);
        exit(EXIT_FAILURE);
    }

    /* sigaction sem SA_RESTART: o Ctrl-C interrompe o select()/read() em curso */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);   /* write() num socket TCP fechado nao pode matar o programa */
    signal(SIGCHLD, SIG_IGN);   /* filhos que servem transferencias sao recolhidos sozinhos */

    Session session = {"", "", 0};

    printf("NetBox Client Started (Phase III) - peer server on TCP port %s\n", peerport);
    printf("Commands: login UID password, logout, unregister, publish filename label,\n"
           "          remove filename, list, versions filename, get filename [UID], exit\n");
    fflush(stdout);

    /* O teclado e lido com read() (e nao fgets) para nao haver dados escondidos
       no buffer do stdio que o select() nao ve. As linhas sao juntadas em 'line'. */
    char line[BUFFER_SIZE];
    size_t used = 0;
    int quit = 0, eof = 0;
    int discarding = 0;         /* 1 enquanto se ignora o resto de uma linha demasiado longa */

    while (!quit && !eof && !g_interrupted) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(STDIN_FILENO, &rfds);
        FD_SET(listen_fd, &rfds);
        int maxfd = listen_fd > STDIN_FILENO ? listen_fd : STDIN_FILENO;

        if (select(maxfd + 1, &rfds, NULL, NULL, NULL) == -1) {
            if (errno == EINTR) continue;       /* ex: Ctrl-C; o while testa g_interrupted */
            perror("select");
            break;
        }

        /* outro utilizador quer descarregar um ficheiro nosso */
        if (FD_ISSET(listen_fd, &rfds))
            p2p_handle_incoming(listen_fd);

        /* comando do utilizador */
        if (FD_ISSET(STDIN_FILENO, &rfds)) {
            ssize_t n = read(STDIN_FILENO, line + used, sizeof(line) - 1 - used);
            if (n == -1) {
                if (errno == EINTR) continue;
                perror("read");
                break;
            }
            if (n == 0) eof = 1;        /* fim do input (Ctrl-D): processa o que restar */
            used += n;
            line[used] = '\0';

            /* processa todas as linhas completas recebidas */
            char *start = line, *nl;
            while (!quit && !g_interrupted && (nl = strchr(start, '\n')) != NULL) {
                *nl = '\0';
                if (discarding) {
                    discarding = 0;     /* fim da linha longa: volta ao normal */
                } else {
                    if (nl > start && nl[-1] == '\r') nl[-1] = '\0';   /* fim de linha Windows */
                    quit = process_command(start, fd, res, &session, peerport, ds_ip, ds_port);
                }
                start = nl + 1;
            }
            if (!quit && eof && *start && !discarding) {
                start[strcspn(start, "\r")] = '\0';
                quit = process_command(start, fd, res, &session, peerport, ds_ip, ds_port);
            }

            /* guarda a parte de uma linha ainda incompleta */
            used = strlen(start);
            memmove(line, start, used + 1);
            if (used == sizeof(line) - 1) {
                if (!discarding) printf("Error: command too long.\n\n");
                discarding = 1;         /* ignora o resto desta linha */
                used = 0;
            }
        }
    }

    if (g_interrupted) printf("\nCaught SIGINT. Shutting down cleanly...\n");
    if (eof && session.logged_in) printf("End of input.\n");
    auto_logout(fd, res, &session);     /* so atua se ainda houver sessao aberta */

    freeaddrinfo(res);
    close(fd);
    close(listen_fd);
    return 0;
}

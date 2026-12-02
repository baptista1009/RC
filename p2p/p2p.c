#include <signal.h>
#include <netinet/in.h>
#include <time.h>
#include "common.h"
#include "p2p.h"
#include "net.h"
#include "validate.h"

#define CHUNK        65536  /* tamanho dos blocos lidos/escritos do ficheiro */
#define MAX_PEERS    64     /* maximo de peers (UIDs) considerados num get */
#define PEER_TIMEOUT 15     /* segundos sem dados do peer ate desistir do download */

static int g_listen_fd = -1;  /* socket de escuta, para o servir durante um download */

/* ======================================================================
 *  Servidor de peer (responde a pedidos GET de outros utilizadores)
 * ====================================================================== */

int p2p_open_server(const char *peerport) {
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags    = AI_PASSIVE;          /* aceitar ligacoes em qualquer interface */

    int err = getaddrinfo(NULL, peerport, &hints, &res);
    if (err != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(err));
        return -1;
    }

    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd == -1) { perror("socket"); freeaddrinfo(res); return -1; }

    /* permite reutilizar o porto logo apos reiniciar o programa */
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    if (bind(fd, res->ai_addr, res->ai_addrlen) == -1) {
        perror("bind");
        freeaddrinfo(res); close(fd);
        return -1;
    }
    freeaddrinfo(res);

    if (listen(fd, 5) == -1) {
        perror("listen");
        close(fd);
        return -1;
    }
    g_listen_fd = fd;
    return fd;
}

/* Le o pedido "GET filename\n" e envia "RGT status [Fsize Fdata]\n". */
static void serve_peer(int cfd) {
    struct timeval tv = {5, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char cmd[8], filename[32];

    /* "GET" seguido de espaco, depois filename seguido de '\n' */
    if (read_word(cfd, cmd, sizeof(cmd)) != ' ' || strcmp(cmd, "GET") != 0 ||
        read_word(cfd, filename, sizeof(filename)) != '\n' ||
        !validate_filename(filename)) {
        write_all(cfd, "RGT ERR\n", 8);
        return;
    }

    FILE *fp = fopen(filename, "rb");
    struct stat st;
    if (fp == NULL || fstat(fileno(fp), &st) == -1 || !S_ISREG(st.st_mode) ||
        st.st_size > MAX_FSIZE) {
        if (fp) fclose(fp);
        write_all(cfd, "RGT NOK\n", 8);
        return;
    }

    char header[64];
    int hlen = snprintf(header, sizeof(header), "RGT OK %ld ", (long)st.st_size);
    if (write_all(cfd, header, hlen) == -1) { fclose(fp); return; }

    /* envia o ficheiro por blocos; write_all trata das escritas parciais */
    char *buf = malloc(CHUNK);
    if (!buf) { fclose(fp); return; }
    size_t n;
    while ((n = fread(buf, 1, CHUNK, fp)) > 0) {
        if (write_all(cfd, buf, n) == -1) { free(buf); fclose(fp); return; }
    }
    free(buf);
    fclose(fp);
    write_all(cfd, "\n", 1);
}

void p2p_handle_incoming(int listen_fd) {
    struct sockaddr_in addr;
    socklen_t addrlen = sizeof(addr);

    int cfd = accept(listen_fd, (struct sockaddr *)&addr, &addrlen);
    if (cfd == -1) {
        if (errno != EINTR) perror("accept");
        return;
    }

    /* Um processo filho serve a transferencia; o pai volta logo ao select().
       Os filhos terminados sao recolhidos automaticamente (SIGCHLD = SIG_IGN no main). */
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        close(listen_fd);
        serve_peer(cfd);
        close(cfd);
        _exit(0);
    }
    if (pid == -1) {            /* sem fork: serve no proprio processo */
        perror("fork");
        serve_peer(cfd);
    }
    close(cfd);
}

/* ======================================================================
 *  Cliente: comando get
 * ====================================================================== */

/* Espera ate 'seconds' segundos que haja dados em fd. Entretanto continua a
   aceitar pedidos de outros peers no socket de escuta: sem isto, enquanto este
   utilizador descarrega um ficheiro grande, nao conseguia servir ninguem.
   Devolve 1 se fd tem dados, 0 em timeout, -1 em erro ou Ctrl-C. */
static int wait_readable(int fd, int seconds) {
    time_t deadline = time(NULL) + seconds;
    while (1) {
        time_t left = deadline - time(NULL);
        if (left <= 0) return 0;

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        int maxfd = fd;
        if (g_listen_fd != -1) {
            FD_SET(g_listen_fd, &rfds);
            if (g_listen_fd > maxfd) maxfd = g_listen_fd;
        }
        struct timeval tv = {left, 0};

        int r = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        if (r == -1) {
            if (errno == EINTR && !g_interrupted) continue;
            return -1;
        }
        if (r == 0) return 0;
        if (g_listen_fd != -1 && FD_ISSET(g_listen_fd, &rfds))
            p2p_handle_incoming(g_listen_fd);
        if (FD_ISSET(fd, &rfds)) return 1;
    }
}

/* Mensagem de erro quando a resposta do peer nao chega ou vem mal formada. */
static void peer_reply_error(const char *uid) {
    if (g_interrupted)
        printf("Download interrupted.\n");
    else if (errno == EAGAIN || errno == EWOULDBLOCK)
        printf("Timeout: peer %s did not reply.\n", uid);
    else
        printf("Invalid reply from peer %s (or connection closed).\n", uid);
}

/* Pede ao DS (TCP) as versoes de filename e guarda os UIDs disponiveis (AVL).
   Devolve o numero de UIDs ou -1 em erro. */
static int available_peers(const char *ds_ip, const char *ds_port, const char *filename,
                           char uids[][7], int max) {
    char msg[64];
    snprintf(msg, sizeof(msg), "VRS %s\n", filename);

    enum { VBUF = 65536 };
    char *buf = malloc(VBUF);
    if (!buf) { perror("malloc"); return -1; }
    if (tcp_request(ds_ip, ds_port, msg, buf, VBUF) <= 0) { free(buf); return -1; }

    const char *sep = " \t\r\n";
    char *save = NULL;
    char *tok = strtok_r(buf, sep, &save);
    if (!tok || strcmp(tok, "RVR") != 0) {
        printf("Invalid reply from DS.\n"); free(buf); return -1;
    }
    tok = strtok_r(NULL, sep, &save);
    if (!tok || strcmp(tok, "OK") != 0) {
        int nok = tok && strcmp(tok, "NOK") == 0;    /* NOK: ninguem partilha o ficheiro */
        if (!nok) printf("Invalid reply from DS.\n");
        free(buf); return nok ? 0 : -1;
    }

    /* cada entrada: UID Fsize label <data/hora (1+ tokens)> AVL|NAV */
    int count = 0;
    while ((tok = strtok_r(NULL, sep, &save)) != NULL) {
        char *uid = tok;
        if (!strtok_r(NULL, sep, &save) || !strtok_r(NULL, sep, &save)) break;
        char *avail = NULL;
        while ((tok = strtok_r(NULL, sep, &save)) != NULL)
            if (strcmp(tok, "AVL") == 0 || strcmp(tok, "NAV") == 0) { avail = tok; break; }
        if (!avail) break;
        if (strcmp(avail, "AVL") == 0 && validate_uid(uid) && count < max)
            strcpy(uids[count++], uid);
    }
    free(buf);
    return count;
}

/* WHR filename UID -> RWH OK IP port. Devolve 1 se obteve a localizacao. */
static int locate_peer(int fd, struct addrinfo *res, const char *filename, const char *uid,
                       char *ip, size_t ip_size, char *port, size_t port_size) {
    char msg[64], reply[BUFFER_SIZE];
    snprintf(msg, sizeof(msg), "WHR %s %s\n", filename, uid);
    if (send_request(fd, res, msg, reply, sizeof(reply)) == -1) return 0;

    char status[16], rip[64], rport[16];
    int n = sscanf(reply, "RWH %15s %63s %15s", status, rip, rport);
    if (n < 1) { printf("Invalid reply from DS.\n"); return 0; }
    if (strcmp(status, "NOK") == 0) {
        printf("Peer %s is no longer available for '%s'.\n", uid, filename);
        return 0;
    }
    if (strcmp(status, "OK") != 0 || n != 3 || !validate_port(rport)) {
        printf("Invalid reply from DS (WHR).\n");
        return 0;
    }
    snprintf(ip, ip_size, "%s", rip);
    snprintf(port, port_size, "%s", rport);
    return 1;
}

/* Liga-se ao peer, envia GET e grava o ficheiro. Devolve 1 em caso de sucesso. */
static int download_from(const char *ip, const char *port, const char *uid,
                         const char *filename) {
    int sfd = tcp_connect(ip, port);
    if (sfd == -1) {
        printf("Could not connect to peer %s (%s:%s).\n", uid, ip, port);
        return 0;
    }

    char msg[64];
    int len = snprintf(msg, sizeof(msg), "GET %s\n", filename);
    if (write_all(sfd, msg, len) == -1) {
        printf("Error sending request to peer %s.\n", uid);
        close(sfd); return 0;
    }

    /* espera pela resposta, servindo outros peers entretanto */
    int w = wait_readable(sfd, PEER_TIMEOUT);
    if (w <= 0) {
        if (w == 0) printf("Timeout: peer %s did not reply.\n", uid);
        else if (g_interrupted) printf("Download interrupted.\n");
        else perror("select");
        close(sfd); return 0;
    }

    char word[16];
    errno = 0;
    int d = read_word(sfd, word, sizeof(word));
    if (d == -1) { peer_reply_error(uid); close(sfd); return 0; }
    if (d != ' ' || strcmp(word, "RGT") != 0) {
        printf("Invalid reply from peer %s.\n", uid);
        close(sfd); return 0;
    }
    errno = 0;
    d = read_word(sfd, word, sizeof(word));
    if (d == -1) { peer_reply_error(uid); close(sfd); return 0; }
    if (d == '\n' && strcmp(word, "NOK") == 0) {
        printf("Peer %s does not have '%s' available.\n", uid, filename);
        close(sfd); return 0;
    }
    if (d == '\n' && strcmp(word, "ERR") == 0) {
        printf("Peer %s rejected the request (ERR).\n", uid);
        close(sfd); return 0;
    }
    if (d != ' ' || strcmp(word, "OK") != 0) {
        printf("Invalid reply from peer %s.\n", uid);
        close(sfd); return 0;
    }

    /* Fsize: ate 8 digitos */
    char fsize_str[16];
    if (read_word(sfd, fsize_str, sizeof(fsize_str)) != ' ' || strlen(fsize_str) == 0 ||
        strlen(fsize_str) > 8 || strspn(fsize_str, "0123456789") != strlen(fsize_str)) {
        printf("Invalid file size received from peer %s.\n", uid);
        close(sfd); return 0;
    }
    long fsize = atol(fsize_str);
    if (fsize > MAX_FSIZE) {
        printf("File announced by peer %s is larger than 10 MB.\n", uid);
        close(sfd); return 0;
    }

    /* grava primeiro num ficheiro temporario: se a transferencia falhar,
       um ficheiro local com o mesmo nome nao fica estragado */
    char tmpname[48];
    snprintf(tmpname, sizeof(tmpname), "%s.part", filename);
    FILE *fp = fopen(tmpname, "wb");
    if (!fp) { perror("fopen"); close(sfd); return 0; }

    char *buf = malloc(CHUNK);
    if (!buf) { fclose(fp); remove(tmpname); close(sfd); return 0; }

    long received = 0;
    int ok = 1;
    while (received < fsize) {
        int w = wait_readable(sfd, PEER_TIMEOUT);  /* continua a servir outros peers */
        if (w <= 0) {
            if (w == 0) printf("Timeout: peer %s stopped sending.\n", uid);
            else if (g_interrupted) printf("Download interrupted.\n");
            ok = 0; break;
        }
        size_t want = (fsize - received) < CHUNK ? (size_t)(fsize - received) : CHUNK;
        ssize_t n = read(sfd, buf, want);        /* read() pode devolver menos bytes */
        if (n == -1 && errno == EINTR && !g_interrupted) continue;
        if (n <= 0) { ok = 0; break; }
        if (fwrite(buf, 1, n, fp) != (size_t)n) { perror("fwrite"); ok = 0; break; }
        received += n;
    }
    free(buf);
    if (fclose(fp) != 0) ok = 0;

    if (!ok) {
        printf("Transfer from peer %s failed (%ld of %ld bytes received).\n",
               uid, received, fsize);
        remove(tmpname);
        close(sfd); return 0;
    }

    /* a mensagem termina com '\n' (nao e grave se faltar: os dados estao completos) */
    char end;
    ssize_t n;
    do { n = read(sfd, &end, 1); } while (n == -1 && errno == EINTR);
    if (n != 1 || end != '\n')
        printf("Warning: reply from peer %s did not end with '\\n'.\n", uid);
    close(sfd);   /* a ligacao e fechada pelo lado que pediu */

    if (rename(tmpname, filename) == -1) {
        perror("rename");
        remove(tmpname);
        return 0;
    }

    char cwd[512];
    if (getcwd(cwd, sizeof(cwd)) == NULL) strcpy(cwd, ".");
    printf("Download successful: '%s' (%ld bytes) received from peer %s (%s:%s).\n",
           filename, fsize, uid, ip, port);
    printf("Stored at: %s/%s\n", cwd, filename);
    return 1;
}

void handle_get(int fd, struct addrinfo *res, const char *ds_ip, const char *ds_port,
                Session *session) {
    char *filename = strtok(NULL, " \t");
    char *uid_arg  = strtok(NULL, " \t");
    char *extra    = strtok(NULL, " \t");

    if (!filename) { printf("Correct usage: get filename [UID]\n"); return; }
    if (extra)     { printf("Error: Too many arguments for get command.\n"); return; }
    if (!validate_filename(filename)) {
        printf("Error: invalid filename (max 24 chars, name.xxx).\n");
        return;
    }
    if (uid_arg && !validate_uid(uid_arg)) {
        printf("Error: UID must have 6 digits.\n");
        return;
    }
    if (uid_arg && session->logged_in && strcmp(uid_arg, session->uid) == 0) {
        printf("Error: %s is your own UID; the file is already in your directory.\n", uid_arg);
        return;
    }

    char uids[MAX_PEERS][7];
    int count;
    if (uid_arg) {                     /* peer escolhido pelo utilizador */
        strcpy(uids[0], uid_arg);
        count = 1;
    } else {                           /* escolhe entre os peers disponiveis */
        count = available_peers(ds_ip, ds_port, filename, uids, MAX_PEERS);
        if (count < 0) return;
        if (count == 0) {
            printf("No available peer is currently sharing '%s'.\n", filename);
            return;
        }
    }

    int tried = 0;
    for (int i = 0; i < count; i++) {
        /* nao faz sentido descarregar de si proprio */
        if (!uid_arg && session->logged_in && strcmp(uids[i], session->uid) == 0) continue;
        tried++;

        char ip[64], port[16];
        if (!locate_peer(fd, res, filename, uids[i], ip, sizeof(ip), port, sizeof(port)))
            continue;
        if (download_from(ip, port, uids[i], filename)) return;
    }

    if (tried == 0)
        printf("The only available copy of '%s' is your own.\n", filename);
    else
        printf("Download of '%s' failed.\n", filename);
}

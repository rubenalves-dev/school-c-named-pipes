
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <signal.h>

#define PIPE_ENERGIA "/tmp/pipe_energia"
#define PIPE_ALERTAS "/tmp/pipe_alertas"

typedef struct{
    int energia_kwh;   // produção do ciclo
    int potencia_kw;   // potência instantânea
} pacote_energia_t;

static int fd_energia_r = -1, fd_alertas_r = -1;
static int fd_energia_w_dummy = -1, fd_alertas_w_dummy = -1;

static void cleanup(void){
    if (fd_energia_r != -1) close(fd_energia_r);
    if (fd_alertas_r != -1) close(fd_alertas_r);
    if (fd_energia_w_dummy != -1) close(fd_energia_w_dummy);
    if (fd_alertas_w_dummy != -1) close(fd_alertas_w_dummy);

    unlink(PIPE_ENERGIA);
    unlink(PIPE_ALERTAS);
}

void criar_fifo_se_precisar(const char *path){
    if (mkfifo(path, 0666) == -1){
        if (errno != EEXIST){
            perror("mkfifo");
            exit(1);
        }
    }
}

void on_sigint(int sig){
    (void)sig;
    write(STDOUT_FILENO, "\n[GESTOR] A encerrar...\n", 24);
    cleanup();
    _exit(0);
}

int main(void){
    printf("[GESTOR] A iniciar...\n");

    criar_fifo_se_precisar(PIPE_ENERGIA);
    criar_fifo_se_precisar(PIPE_ALERTAS);

    // Abrir leitura non blocking
    fd_energia_r = open(PIPE_ENERGIA, O_RDONLY | O_NONBLOCK);
    if (fd_energia_r == -1) { perror("open energia (R)"); cleanup(); return 1; }

    fd_alertas_r = open(PIPE_ALERTAS, O_RDONLY | O_NONBLOCK);
    if (fd_alertas_r == -1) { perror("open alertas (R)"); cleanup(); return 1; }

    // Truque para FIFO não dar EOF quando não há writers, manter um writer dummy aberto
    fd_energia_w_dummy = open(PIPE_ENERGIA, O_WRONLY | O_NONBLOCK);
    fd_alertas_w_dummy = open(PIPE_ALERTAS, O_WRONLY | O_NONBLOCK);
    // Se falhar, não é fatal, mas ajuda na estabilidade

    long long total_kwh = 0;
    int ultima_potencia = 0;

    printf("[GESTOR] A monitorizar...\n");

    while (1){
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd_energia_r, &rfds);
        FD_SET(fd_alertas_r, &rfds);

        int maxfd = (fd_energia_r > fd_alertas_r) ? fd_energia_r : fd_alertas_r;

        int r = select(maxfd + 1, &rfds, NULL, NULL, NULL);
        if (r == -1){
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        // Pipe energia, pode haver varios pacotes "de rajada"
        if (FD_ISSET(fd_energia_r, &rfds)){
            while (1){
                pacote_energia_t p;
                ssize_t n = read(fd_energia_r, &p, sizeof(p));
                if (n == (ssize_t) sizeof(p)){
                    total_kwh += p.energia_kwh;
                    ultima_potencia = p.potencia_kw;
                    printf("[DADOS] Energia Total Produzida: %lld kWh | [DADOS] Potência Instantânea: %d kW\n",
                           total_kwh, ultima_potencia);
                    fflush(stdout);
                } else if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)){
                    break; // não há mais dados agora
                } else if (n == 0){
                    break; // EOF (nenhum writer), fica à espera que voltem a ligar
                } else {
                    // leitura parcial ou erro
                    if (n == -1) perror("read energia");
                    break;
                }
            }
        }

        if (FD_ISSET(fd_alertas_r, &rfds)){
            while (1){
                char buf[256];
                ssize_t n = read(fd_alertas_r, buf, sizeof(buf) - 1);
                if (n > 0){
                    buf[n] = '\0';
                    // Pode vir mais do que uma mensagem de uma vez
                    printf("[ALERTA] %s\n", buf);
                    fflush(stdout);
                } else if (n == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)){
                    break;
                } else if (n == 0){
                    break;
                } else {
                    perror("read alertas");
                    break;
                }
            }
        }
    }

    cleanup();
    return 0;
}

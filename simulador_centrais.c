#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <signal.h>

#define PIPE_ENERGIA "/tmp/pipe_energia"
#define PIPE_ALERTAS "/tmp/pipe_alertas"

#define SHM_NAME "shm_centrais_estado"

typedef struct {
    pid_t pid;
    int estado; // 0- ativo, 1- manutencao
} central_entry_t;

typedef struct {
    int n;
} shm_header_t;

typedef struct {
    int energia_kwh;
    int potencia_kw;
} pacote_energia_t;

static volatile sig_atomic_t stop_flag = 0;

static void on_sigint(int sig) {
    (void)sig;
    stop_flag = 1;
}

static int abrir_fifo_write_retry(const char *path) {
    // Se o gestor ainda não abriu para leitura, open(O_WRONLY) pode bloquear
    // Para não bloquear fazemos O_NONBLOCK
    while (!stop_flag) {
        int fd = open(path, O_WRONLY | O_NONBLOCK);
        if (fd != -1) return fd;
        if (errno == ENXIO || errno == ENOENT) {
            usleep(200 * 1000);
            continue;
        }
        perror("open fifo write");
        return -1;
    }
    return -1;
}

static pid_t pid_minimo_ativo(central_entry_t *entries, int n) {
    pid_t min = 0;
    for (int i = 0; i < n; i++) {
        if (entries[i].pid > 0 && entries[i].estado == 0) {
            if (min == 0 || entries[i].pid < min)
                min = entries[i].pid;
        }
    }
    return min;
}

static void enviar_alerta(int fd_alertas, pid_t pid_alvo, int novo_estado) {
    char msg[200];
    if (novo_estado == 1) {
        snprintf(msg, sizeof(msg),
                 "Aviso: A central %d entrou em manutencao.", pid_alvo);
    } else {
        snprintf(msg, sizeof(msg),
                 "Aviso: A central %d terminou a manutencao.", pid_alvo);
    }
    ssize_t w = write(fd_alertas, msg, strlen(msg) + 1);
    if (w == -1) {
        perror("[CENTRAL] Alerta");
    }
}

static void loop_central(int idx, int n, shm_header_t *shm) {
    central_entry_t *entries =
        (central_entry_t *)((char *)shm + sizeof(shm_header_t));

    signal(SIGINT, on_sigint);

    int fd_energia = abrir_fifo_write_retry(PIPE_ENERGIA);
    if (fd_energia == -1) exit(1);

    int fd_alertas = abrir_fifo_write_retry(PIPE_ALERTAS);
    if (fd_alertas == -1) {
        close(fd_energia);
        exit(1);
    }

    entries[idx].pid = getpid();
    entries[idx].estado = 0; // Ativo

    int *last_estado = (int *)calloc((size_t)n, sizeof(int));
    if (!last_estado) {
        perror("calloc");
        exit(1);
    }

    for (int i = 0; i < n; i++)
        last_estado[i] = entries[i].estado;

    // Random seed diferente por processo
    srand((unsigned)time(NULL) ^ (unsigned)getpid());

    while (!stop_flag) {
        // Se ativo, produz
        if (entries[idx].estado == 0) {
            pacote_energia_t p;
            p.energia_kwh = (rand() % 500) + 50;
            p.potencia_kw = (rand() % 900) + 100;

            // Envia para o gestor
            ssize_t w = write(fd_energia, &p, sizeof(p));
            if (w == -1) {
                // Se o gestor fechou o pipe, o write pode falhar
                perror("[CENTRAL] write energia");
            }

            // Aleatoriamente entra em manutencao
            if ((rand() % 100) < 5) {
                entries[idx].estado = 1; // Manutencao
                sleep(30);               // Dorme 30 segundos
                entries[idx].estado = 0; // Ativo
            }
        } else {
            usleep(300 * 1000);
        }

        pid_t eleito = pid_minimo_ativo(entries, n);
        int sou_eleito =
            (eleito != 0 && getpid() == eleito && entries[idx].estado == 0);

        if (sou_eleito) {
            for (int i = 0; i < n; i++) {
                if (i == idx) continue;
                int atual = entries[i].estado;
                if (atual != last_estado[i] && entries[i].pid > 0) {
                    // Mudanca detectada, enviar alerta
                    enviar_alerta(fd_alertas, entries[i].pid, atual);
                    last_estado[i] = atual;
                }
            }
        } else {
            for (int i = 0; i < n; i++) {
                last_estado[i] = entries[i].estado;
            }
        }

        usleep(500 * 1000);
    }

    free(last_estado);
    close(fd_energia);
    close(fd_alertas);
    exit(0);
}

int main(int argc, char **argv) {
    signal(SIGINT, on_sigint);

    if (argc != 2) {
        fprintf(stderr, "Uso: %s <N> (número de 1 a 200)\n", argv[0]);
        return 1;
    }

    int n = atoi(argv[1]);
    if (n <= 0 || n > 200) {
        fprintf(stderr, "N invalido. Usa 1..200\n");
        return 1;
    }

    int shm_fd = shm_open(SHM_NAME, O_CREAT | O_RDWR, 0666);
    if (shm_fd == -1) {
        perror("shm_open");
        return 1;
    }

    size_t shm_size =
        sizeof(shm_header_t) + (size_t)n * sizeof(central_entry_t);
    if (ftruncate(shm_fd, (off_t)shm_size) == -1) {
        perror("ftruncate");
        return 1;
    }

    shm_header_t *shm =
        mmap(NULL, shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shm == MAP_FAILED) {
        perror("mmap");
        return 1;
    }

    shm->n = n;

    central_entry_t *entries =
        (central_entry_t *)((char *)shm + sizeof(shm_header_t));

    for (int i = 0; i < n; i++) {
        entries[i].pid = 0;
        entries[i].estado = 0;
    }

    printf("[SIMULADOR] Vou criar %d centrais...\n", n);

    // Criar filhos
    for (int i = 0; i < n; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            stop_flag = 1;
            break;
        }
        if (pid == 0) {
            loop_central(i, n, shm);
        }

        entries[i].pid = pid;
        entries[i].estado = 0;
    }

    // Pai espera pelos filhos
    while (!stop_flag) {
        int status;
        pid_t ended = waitpid(-1, &status, WNOHANG);
        if (ended == 0) {
            usleep(300 * 1000);
            continue;
        }
        if (ended == -1) {
            if (errno == EINTR) continue;
            break;
        }
    }

    if (stop_flag) {
        printf("\n[SIMULADOR] A encerrar. Vou esperar pelos filhos...\n");
        for (int i = 0; i < n; i++)
            wait(NULL);
    }

    munmap(shm, shm_size);
    close(shm_fd);
    shm_unlink(SHM_NAME);

    printf("[SIMULADOR] Terminado.\n");
    return 0;
}

// cliente.c - Grupo 2 - Guilherme Rodrigues (n 139920), Rodrigo Morgadinho (139936), Simao Dias (n 139909), Thais Patricio (n 139923)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <termios.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <locale.h>

// variaveis globais
#define TAM_BUFFER 1024
#define TAM_NOME 32
#define MAX_TENTATIVAS 15

int socket_cliente = -1;
volatile int a_correr = 1;

/* Estado do cliente na fase de chat (apos autenticacao) */
typedef enum
{
    EST_CHAT_ESPERA = 0, // ligado mas sem outro cliente
    EST_CHAT_ACTIVO,
    EST_CHAT_AGUARDA_ENTER // outro saiu, agurada enter
} EstadoChat;

volatile EstadoChat estado_chat = EST_CHAT_ESPERA;
char nome_par[TAM_NOME] = {0};
pthread_mutex_t mutex_estado = PTHREAD_MUTEX_INITIALIZER;

// leitura/escrita no socket

static ssize_t enviar_linha(int sock, const char *s)
{
    char tmp[TAM_BUFFER + 4];
    snprintf(tmp, sizeof(tmp), "%s\n", s);
    return send(sock, tmp, strlen(tmp), 0);
}

static int recv_linha(int sock, char *buf, int max)
{
    int total = 0;
    while (total < max - 1)
    {
        char c;
        int n = recv(sock, &c, 1, 0);
        if (n <= 0)
            return n;
        if (c == '\n')
            break;
        if (c == '\r')
            continue;
        buf[total++] = c;
    }
    buf[total] = '\0';
    return total;
}

// gestao terminal

static struct termios termios_original;
static int termios_guardado = 0;

static void desligar_eco(void)
{
    struct termios t;
    if (tcgetattr(0, &t) != 0)
        return;
    if (!termios_guardado)
    {
        termios_original = t;
        termios_guardado = 1;
    }
    t.c_lflag &= ~ECHO;
    t.c_lflag |= ECHONL;
    tcsetattr(0, TCSANOW, &t);
}

static void ligar_eco(void)
{
    if (termios_guardado)
        tcsetattr(0, TCSANOW, &termios_original);
}

// texto de controlo para user
static const char *prompt_para_estado(EstadoChat e)
{
    switch (e)
    {
    case EST_CHAT_ACTIVO:
        return "> ";
    case EST_CHAT_AGUARDA_ENTER:
        return "";
    case EST_CHAT_ESPERA:
    default:
        return "";
    }
}

static void imprimir_inline(const char *msg)
{
    printf("\r\033[K%s\n", msg);
    pthread_mutex_lock(&mutex_estado);
    EstadoChat e = estado_chat;
    pthread_mutex_unlock(&mutex_estado);
    printf("%s", prompt_para_estado(e));
    fflush(stdout);
}

// autenticacao do cliente

static int autenticar_cliente(int sock)
{
    char linha[TAM_BUFFER];
    char input[TAM_BUFFER];

    while (1)
    {
        int n = recv_linha(sock, linha, TAM_BUFFER);
        if (n <= 0)
        {
            printf("\n[!] Ligacao perdida durante a autenticacao.\n");
            return -1;
        }

        if (strcmp(linha, "[OK]") == 0)
            return 0;

        if (strncmp(linha, "[?] ", 4) == 0)
        {
            const char *prompt = linha + 4;
            printf("%s", prompt);
            fflush(stdout);

            int e_password = (strstr(prompt, "assword") != NULL ||
                              strstr(prompt, "ASSWORD") != NULL);
            if (e_password)
                desligar_eco();

            if (fgets(input, sizeof(input), stdin) == NULL)
            {
                if (e_password)
                    ligar_eco();
                return -1;
            }
            if (e_password)
                ligar_eco();

            input[strcspn(input, "\r\n")] = '\0';
            if (enviar_linha(sock, input) < 0)
                return -1;
        }
        else if (strncmp(linha, "[!] ", 4) == 0)
        {
            printf("%s\n", linha + 4);
        }
        else
        {
            printf("%s\n", linha);
        }
    }
}

// thread receber mensagens do servidor

static void *thread_receber(void *arg)
{
    (void)arg;
    char linha[TAM_BUFFER];

    while (a_correr)
    {
        int n = recv_linha(socket_cliente, linha, TAM_BUFFER);
        if (n <= 0)
        {
            // saida não foi user, logo servidor abaixo
            if (a_correr)
            {
                ligar_eco();
                printf("\n\033[K[!] Ligacao com o servidor perdida.\n");
                printf("[!] A fechar sessão...\n");
                fflush(stdout);
                a_correr = 0;
                exit(0); // forçar saida
            }
            break;
        }

        // avisos ao user
        if (strcmp(linha, "[HIST_START]") == 0)
        {
            imprimir_inline("--- Ultimas mensagens anteriores ---");
            continue;
        }
        if (strcmp(linha, "[HIST_END]") == 0)
        {
            imprimir_inline("--- (Nova Conversa) ---");
            continue;
        }
        if (strncmp(linha, "[HIST] ", 7) == 0)
        {
            char tmp[TAM_BUFFER + 8];
            snprintf(tmp, sizeof(tmp), "  %s", linha + 7);
            imprimir_inline(tmp);
            continue;
        }
        if (strncmp(linha, "[PAIR] ", 7) == 0)
        {
            pthread_mutex_lock(&mutex_estado);
            strncpy(nome_par, linha + 7, sizeof(nome_par) - 1);
            nome_par[sizeof(nome_par) - 1] = '\0';
            estado_chat = EST_CHAT_ACTIVO;
            pthread_mutex_unlock(&mutex_estado);

            char tmp[128];
            snprintf(tmp, sizeof(tmp),
                     "*** Conversa com %s ***", nome_par);
            imprimir_inline(tmp);
            continue;
        }
        if (strcmp(linha, "[LEFT]") == 0)
        {
            pthread_mutex_lock(&mutex_estado);
            estado_chat = EST_CHAT_AGUARDA_ENTER;
            nome_par[0] = '\0';
            pthread_mutex_unlock(&mutex_estado);

            imprimir_inline("(prima Enter para continuar)");
            continue;
        }
        if (strncmp(linha, "[!] ", 4) == 0)
        {
            imprimir_inline(linha + 4);
            continue;
        }

        // mensagem normal chat
        imprimir_inline(linha);
    }

    return NULL;
}

// chat após autenticação
static void ciclo_chat(void)
{
    char buffer[TAM_BUFFER];

    while (a_correr)
    {
        pthread_mutex_lock(&mutex_estado);
        EstadoChat e = estado_chat;
        pthread_mutex_unlock(&mutex_estado);

        printf("%s", prompt_para_estado(e));
        fflush(stdout);

        if (fgets(buffer, TAM_BUFFER, stdin) == NULL)
            break;
        if (!a_correr)
            break;

        buffer[strcspn(buffer, "\r\n")] = '\0';

        pthread_mutex_lock(&mutex_estado);
        e = estado_chat;
        pthread_mutex_unlock(&mutex_estado);

        // outro saiu
        if (e == EST_CHAT_AGUARDA_ENTER)
        {
            // limpar ecrã
            printf("\033[2J\033[H");
            printf("===========================================\n");
            printf("        A aguardar novo utilizador...\n");
            printf("===========================================\n");
            fflush(stdout);

            pthread_mutex_lock(&mutex_estado);
            estado_chat = EST_CHAT_ESPERA;
            pthread_mutex_unlock(&mutex_estado);

            // abrir slot para novoo cliente
            enviar_linha(socket_cliente, "[READY]");
            continue;
        }

        // espera novo parceiro
        if (e == EST_CHAT_ESPERA)
        {
            // ignorar o que foi escrito excepto "exit"
            if (strcmp(buffer, "exit") == 0)
            {
                enviar_linha(socket_cliente, "exit");
                a_correr = 0;
                break;
            }
            continue;
        }

        // normal
        if (strcmp(buffer, "exit") == 0)
        {
            enviar_linha(socket_cliente, "exit");
            a_correr = 0;
            break;
        }

        if (strlen(buffer) == 0)
            continue;

        if (enviar_linha(socket_cliente, buffer) < 0)
        {
            perror("Erro ao enviar");
            break;
        }
    }
}

// ligar ao servidor
// tentar resolver erro de servidoor desconectado
static int ligar_servidor(const char *host, int porta)
{
    struct addrinfo hints, *res;
    char porta_str[8];
    snprintf(porta_str, sizeof(porta_str), "%d", porta);

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    for (int tentativa = 1; tentativa <= MAX_TENTATIVAS; tentativa++)
    {
        int r = getaddrinfo(host, porta_str, &hints, &res);
        if (r != 0)
        {
            printf("[%d/%d] A aguardar DNS para '%s'... (%s)\n",
                   tentativa, MAX_TENTATIVAS, host, gai_strerror(r));
            fflush(stdout);
            sleep(1);
            continue;
        }

        int sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (sock < 0)
        {
            perror("socket");
            freeaddrinfo(res);
            return -1;
        }

        if (connect(sock, res->ai_addr, res->ai_addrlen) == 0)
        {
            freeaddrinfo(res);
            return sock;
        }

        printf("[%d/%d] Servidor ainda nao esta pronto, a aguardar...\n",
               tentativa, MAX_TENTATIVAS);
        fflush(stdout);
        freeaddrinfo(res);
        close(sock);
        sleep(1);
    }
    return -1;
}

// main
int main(int argc, char *argv[])
{
    const char *host_servidor = "127.0.0.1";
    int porta = 5678;

    if (argc > 1)
        host_servidor = argv[1];
    if (argc > 2)
        porta = atoi(argv[2]);

    setlocale(LC_ALL, "");
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    socket_cliente = ligar_servidor(host_servidor, porta);
    if (socket_cliente < 0)
    {
        fprintf(stderr, "Nao foi possivel ligar ao servidor.\n");
        return 1;
    }

    printf("================================================\n");
    printf("   Bem-Vindo  ::  %s:%d\n", host_servidor, porta);
    printf("================================================\n");

    // autenticar
    if (autenticar_cliente(socket_cliente) != 0)
    {
        printf("Autenticacao falhou. A terminar.\n");
        close(socket_cliente);
        return 1;
    }

    printf("\nLigado. Escreve 'exit' para sair.\n");
    printf("-----------------------------------------\n");

    // thread receber
    pthread_t tid;
    if (pthread_create(&tid, NULL, thread_receber, NULL) != 0)
    {
        perror("pthread_create");
        close(socket_cliente);
        return 1;
    }

    // chat
    ciclo_chat();

    // fechar
    a_correr = 0;
    shutdown(socket_cliente, SHUT_RDWR);
    pthread_join(tid, NULL);
    close(socket_cliente);
    ligar_eco();

    printf("\nA encerrar. Ate breve!\n");
    return 0;
}

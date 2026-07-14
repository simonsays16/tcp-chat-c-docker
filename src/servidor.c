// servidor.c - Grupo 2 - Guilherme Rodrigues (n 139920), Rodrigo Morgadinho (139936), Simao Dias (n 139909), Thais Patricio (n 139923)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ctype.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <openssl/evp.h>
#include <locale.h>

#define PORTA 5678
#define MAX_CLIENTES 2
#define TAM_BUFFER 1024
#define TAM_NOME 32
#define TAM_PASS 64
#define MAX_HIST 5 // ultimas 5 mensagens a enviar ao emparelhar
#define DIR_DADOS "data"
#define FICH_USERS "data/users.txt"
#define DIR_USERS "data/users"

static const unsigned char AES_KEY[32] = "hkYubsFMk9mZ5CHpdLRZXqzr4XVzPZMP";
static const unsigned char AES_IV[16] = "Ni0O8B836jDFvyIs";

// Estado de um cliente no servidor
typedef enum
{
    EST_LIVRE = 0, // slot vazio
    EST_AUTH,      // a autenticar (fez accept, ainda nao logou)
    EST_ESPERA,    // autenticado mas sem par
    EST_PAR        // emparelhado com outro cliente
} EstadoCliente;

typedef struct
{
    int socket;
    char nome[TAM_NOME]; // nome ja em minusculas
    EstadoCliente estado;
    int par; // indice do par, -1 se nenhum
} Cliente;

// Variaveis globais
Cliente clientes[MAX_CLIENTES];
pthread_mutex_t mutex_clientes = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t mutex_ficheiros = PTHREAD_MUTEX_INITIALIZER; // protege users.txt e historicos
sem_t semaforo_vagas;

// Envia uma string completa pelo socket.
static ssize_t enviar_str(int sock, const char *s)
{
    return send(sock, s, strlen(s), 0);
}

// Le do socket ate encontrar '\n' (ou enchermos o buffer).
// Devolve numero de bytes lidos , 0 em EOF, -1 em erro.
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

// Encriptacao (com openssl evp e AES-256-CBC)
static int encriptar(const char *plain, char *hex_out, int max_out)
{
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx)
        return -1;
    if (EVP_EncryptInit_ex(ctx, EVP_aes_256_cbc(), NULL, AES_KEY, AES_IV) != 1)
    {
        EVP_CIPHER_CTX_free(ctx);
        return -1;
    }

    int plen = (int)strlen(plain);
    unsigned char cipher[256];
    int clen = 0, flen = 0;

    if (EVP_EncryptUpdate(ctx, cipher, &clen,
                          (const unsigned char *)plain, plen) != 1)
    {
        EVP_CIPHER_CTX_free(ctx);
        return -1;
    }
    if (EVP_EncryptFinal_ex(ctx, cipher + clen, &flen) != 1)
    {
        EVP_CIPHER_CTX_free(ctx);
        return -1;
    }
    clen += flen;

    if (clen * 2 + 1 > max_out)
    {
        EVP_CIPHER_CTX_free(ctx);
        return -1;
    }
    for (int i = 0; i < clen; i++)
        sprintf(hex_out + i * 2, "%02x", cipher[i]);
    hex_out[clen * 2] = '\0';

    EVP_CIPHER_CTX_free(ctx);
    return 0;
}

// Desencripta um string hex e devolve o texto original.
static int desencriptar(const char *hex_in, char *plain_out, int max_out)
{
    int hlen = (int)strlen(hex_in);
    if (hlen % 2 != 0 || hlen / 2 > 256)
        return -1;
    int clen = hlen / 2;
    unsigned char cipher[256];
    for (int i = 0; i < clen; i++)
    {
        unsigned int b;
        if (sscanf(hex_in + i * 2, "%2x", &b) != 1)
            return -1;
        cipher[i] = (unsigned char)b;
    }

    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    if (!ctx)
        return -1;
    if (EVP_DecryptInit_ex(ctx, EVP_aes_256_cbc(), NULL, AES_KEY, AES_IV) != 1)
    {
        EVP_CIPHER_CTX_free(ctx);
        return -1;
    }

    int plen = 0, flen = 0;
    if (EVP_DecryptUpdate(ctx, (unsigned char *)plain_out, &plen,
                          cipher, clen) != 1)
    {
        EVP_CIPHER_CTX_free(ctx);
        return -1;
    }
    if (EVP_DecryptFinal_ex(ctx, (unsigned char *)plain_out + plen, &flen) != 1)
    {
        EVP_CIPHER_CTX_free(ctx);
        return -1;
    }
    plen += flen;
    if (plen >= max_out)
    {
        EVP_CIPHER_CTX_free(ctx);
        return -1;
    }
    plain_out[plen] = '\0';

    EVP_CIPHER_CTX_free(ctx);
    return 0;
}

// gestao de users
static int validar_username(const char *nome)
{
    int len = (int)strlen(nome);
    if (len < 3 || len >= TAM_NOME)
        return 0;
    for (int i = 0; i < len; i++)
        if (!isalnum((unsigned char)nome[i]))
            return 0;
    return 1;
}

static void para_minusculas(char *s)
{
    for (; *s; s++)
        *s = (char)tolower((unsigned char)*s);
}

// garante que as patsas data e users existem
static void garantir_diretorios(void)
{
    mkdir(DIR_DADOS, 0755);
    mkdir(DIR_USERS, 0755);
}

// pasta user
static void criar_pasta_user(const char *nome)
{
    char caminho[256];
    snprintf(caminho, sizeof(caminho), "%s/%s", DIR_USERS, nome);
    mkdir(caminho, 0755);
}

// procura user no txt (valor antes de -)
static int procurar_user(const char *nome, char *hex_pass_out, int max_out)
{
    pthread_mutex_lock(&mutex_ficheiros);
    FILE *f = fopen(FICH_USERS, "r");
    if (!f)
    {
        pthread_mutex_unlock(&mutex_ficheiros);
        return 0;
    }

    char linha[512];
    int encontrado = 0;

    while (fgets(linha, sizeof(linha), f))
    {
        linha[strcspn(linha, "\r\n")] = '\0';
        char *sep = strchr(linha, '-');
        if (!sep)
            continue;
        *sep = '\0';
        const char *user = linha;
        const char *pass_hex = sep + 1;

        if (strcmp(user, nome) == 0)
        {
            if (hex_pass_out)
                snprintf(hex_pass_out, max_out, "%s", pass_hex);
            encontrado = 1;
            break;
        }
    }

    fclose(f);
    pthread_mutex_unlock(&mutex_ficheiros);
    return encontrado;
}

// regista user, cria pasta e encript pass
static int registar_user(const char *nome, const char *pass_clara)
{
    char hex_pass[512];
    if (encriptar(pass_clara, hex_pass, sizeof(hex_pass)) != 0)
        return -1;

    pthread_mutex_lock(&mutex_ficheiros);
    FILE *f = fopen(FICH_USERS, "a");
    if (!f)
    {
        pthread_mutex_unlock(&mutex_ficheiros);
        return -1;
    }
    fprintf(f, "%s-%s\n", nome, hex_pass);
    fclose(f);
    pthread_mutex_unlock(&mutex_ficheiros);

    criar_pasta_user(nome);
    return 0;
}

// verifica login e desenripta pass
static int verificar_login(const char *nome, const char *pass_clara)
{
    char hex_pass[512];
    if (!procurar_user(nome, hex_pass, sizeof(hex_pass)))
        return 0;

    char pass_guardada[TAM_PASS];
    if (desencriptar(hex_pass, pass_guardada, sizeof(pass_guardada)) != 0)
        return 0;

    return strcmp(pass_guardada, pass_clara) == 0;
}

// Historico de conversa entre dois utilizadores guardado em pastas.

static void guardar_no_historico(const char *userA, const char *userB,
                                 const char *quem, const char *msg)
{
    pthread_mutex_lock(&mutex_ficheiros);

    char caminho[512];

    snprintf(caminho, sizeof(caminho), "%s/%s/%s.txt", DIR_USERS, userA, userB);
    FILE *fa = fopen(caminho, "a");
    if (fa)
    {
        fprintf(fa, "%s: %s\n", quem, msg);
        fclose(fa);
    }

    snprintf(caminho, sizeof(caminho), "%s/%s/%s.txt", DIR_USERS, userB, userA);
    FILE *fb = fopen(caminho, "a");
    if (fb)
    {
        fprintf(fb, "%s: %s\n", quem, msg);
        fclose(fb);
    }

    pthread_mutex_unlock(&mutex_ficheiros);
}

//* Envia ao 'sock' as ultimas linhas do ficheiro1 para fazer um display ao user

static void enviar_historico(int sock, const char *userA, const char *userB)
{
    char caminho[512];
    snprintf(caminho, sizeof(caminho), "%s/%s/%s.txt", DIR_USERS, userA, userB);

    pthread_mutex_lock(&mutex_ficheiros);
    FILE *f = fopen(caminho, "r");
    pthread_mutex_unlock(&mutex_ficheiros);

    if (!f)
    {
        enviar_str(sock, "[HIST_END]\n");
        return;
    }

    // Buffer circular para guardar so as ultimas MAX_HIST linhas
    char historico[MAX_HIST][512];
    int n = 0;
    char linha[512];

    pthread_mutex_lock(&mutex_ficheiros);
    while (fgets(linha, sizeof(linha), f))
    {
        linha[strcspn(linha, "\r\n")] = '\0';
        snprintf(historico[n % MAX_HIST], sizeof(historico[0]), "%s", linha);
        n++;
    }
    fclose(f);
    pthread_mutex_unlock(&mutex_ficheiros);

    int inicio = (n > MAX_HIST) ? n - MAX_HIST : 0;
    int total = (n > MAX_HIST) ? MAX_HIST : n;

    if (total > 0)
    {
        enviar_str(sock, "[HIST_START]\n");
        for (int i = 0; i < total; i++)
        {
            char saida[600];
            snprintf(saida, sizeof(saida), "[HIST] %s\n",
                     historico[(inicio + i) % MAX_HIST]);
            enviar_str(sock, saida);
        }
    }
    enviar_str(sock, "[HIST_END]\n");
}

// Autenticacao (executada antes de entrar no chat)

static int autenticar(int sock, char *nome_out)
{
    char buf[TAM_BUFFER];
    int n;

    //  Escolher modo (Login/Registar)
    char modo = '\0';
    while (modo != '0' && modo != '1')
    {
        enviar_str(sock, "[?] Login (0) ou Registar (1)? \n");
        n = recv_linha(sock, buf, TAM_BUFFER);
        if (n <= 0)
            return -1;
        if (strlen(buf) >= 1)
            modo = (char)toupper((unsigned char)buf[0]);
        if (modo != '0' && modo != '1')
            enviar_str(sock, "[!] Opcao invalida. Usa 1 ou 0.\n");
    }

    // Username
    char user[TAM_NOME];
    while (1)
    {
        enviar_str(sock,
                   "[?] Username (min 3 caracteres, so letras e numeros): \n");
        n = recv_linha(sock, buf, TAM_BUFFER);
        if (n <= 0)
            return -1;

        if (!validar_username(buf))
        {
            enviar_str(sock, "[!] Username invalido. Tenta de novo.\n");
            continue;
        }
        para_minusculas(buf);
        snprintf(user, sizeof(user), "%s", buf);

        if (modo == '1') // Registo
        {
            if (procurar_user(user, NULL, 0))
            {
                enviar_str(sock,
                           "[!] Esse username ja existe. Escolhe outro.\n");
                continue;
            }
            break;
        }
        else // Login
        {
            if (!procurar_user(user, NULL, 0))
            {
                enviar_str(sock,
                           "[!] Esse username nao existe. Tenta de novo.\n");
                continue;
            }
            break;
        }
    }

    // Password
    while (1)
    {
        enviar_str(sock, "[?] Password: \n");
        n = recv_linha(sock, buf, TAM_BUFFER);
        if (n <= 0)
            return -1;
        if (strlen(buf) == 0)
        {
            enviar_str(sock, "[!] Password nao pode ser vazia.\n");
            continue;
        }
        if (strlen(buf) >= TAM_PASS)
        {
            enviar_str(sock, "[!] Password demasiado longa.\n");
            continue;
        }

        if (modo == '1')
        {
            if (registar_user(user, buf) != 0)
            {
                enviar_str(sock, "[!] Erro ao registar utilizador.\n");
                return -1;
            }
            enviar_str(sock, "[!] Utilizador criado com sucesso.\n");
            break;
        }
        else
        { // verifucar login
            if (!verificar_login(user, buf))
            {
                enviar_str(sock, "[!] Password incorreta. Tenta de novo.\n");
                continue;
            }
            enviar_str(sock, "[!] Login efectuado com sucesso.\n");
            break;
        }
    }

    //. Verificar se o user ja esta ligado noutro slot
    pthread_mutex_lock(&mutex_clientes);
    int ja_ligado = 0;
    for (int i = 0; i < MAX_CLIENTES; i++)
    {
        if ((clientes[i].estado == EST_ESPERA || clientes[i].estado == EST_PAR) &&
            strcmp(clientes[i].nome, user) == 0)
        {
            ja_ligado = 1;
            break;
        }
    }
    pthread_mutex_unlock(&mutex_clientes);

    if (ja_ligado)
    {
        enviar_str(sock,
                   "[!] Este utilizador ja se encontra ligado noutro cliente.\n");
        return -1;
    }

    snprintf(nome_out, TAM_NOME, "%s", user);
    enviar_str(sock, "[OK]\n");
    return 0;
}

// Emparelhamento dinamico

static void tentar_emparelhar(int meu)
{
    pthread_mutex_lock(&mutex_clientes);
    if (clientes[meu].estado != EST_ESPERA)
    {
        pthread_mutex_unlock(&mutex_clientes);
        return;
    }

    int outro = -1;
    for (int i = 0; i < MAX_CLIENTES; i++)
    {
        if (i != meu && clientes[i].estado == EST_ESPERA)
        {
            outro = i;
            break;
        }
    }
    if (outro < 0)
    {
        pthread_mutex_unlock(&mutex_clientes);
        return;
    }

    clientes[meu].estado = EST_PAR;
    clientes[meu].par = outro;
    clientes[outro].estado = EST_PAR;
    clientes[outro].par = meu;

    char nome_meu[TAM_NOME], nome_outro[TAM_NOME];
    int sock_meu = clientes[meu].socket;
    int sock_outro = clientes[outro].socket;
    snprintf(nome_meu, sizeof(nome_meu), "%s", clientes[meu].nome);
    snprintf(nome_outro, sizeof(nome_outro), "%s", clientes[outro].nome);
    pthread_mutex_unlock(&mutex_clientes);

    char msg[128];
    snprintf(msg, sizeof(msg), "[PAIR] %s\n", nome_outro);
    enviar_str(sock_meu, msg);
    snprintf(msg, sizeof(msg), "[PAIR] %s\n", nome_meu);
    enviar_str(sock_outro, msg);

    // Enviar ultimas 5 mensagens do historico a cada lado
    enviar_historico(sock_meu, nome_meu, nome_outro);
    enviar_historico(sock_outro, nome_outro, nome_meu);

    printf("[SERVIDOR] Em Conversa: %s <-> %s\n", nome_meu, nome_outro);
}

// Se 'meu' estiver emparelhado, avisa o par e poe o par de volta em EST_ESPERA.
static void desemparelhar(int meu)
{
    pthread_mutex_lock(&mutex_clientes);
    if (clientes[meu].estado != EST_PAR)
    {
        pthread_mutex_unlock(&mutex_clientes);
        return;
    }
    int par = clientes[meu].par;
    if (par < 0 || clientes[par].estado != EST_PAR ||
        clientes[par].par != meu)
    {
        pthread_mutex_unlock(&mutex_clientes);
        return;
    }

    // O proprio 'meu' deixa de estar emparelhado tambem, mas vai cair no cleanup logo a seguir.
    clientes[par].estado = EST_ESPERA;
    clientes[par].par = -1;
    clientes[meu].par = -1;

    int sock_par = clientes[par].socket;
    char nome_meu[TAM_NOME];
    snprintf(nome_meu, sizeof(nome_meu), "%s", clientes[meu].nome);
    pthread_mutex_unlock(&mutex_clientes);

    char msg[128];
    snprintf(msg, sizeof(msg), ">>> %s saiu da conversa\n", nome_meu);
    enviar_str(sock_par, msg);
    enviar_str(sock_par, "[LEFT]\n");
}

// SECCAO 7 - Thread principal de cada cliente

static void *tratar_cliente(void *arg)
{
    int indice = *(int *)arg;
    free(arg);
    int sock = clientes[indice].socket;

    // Fase de autenticacao
    char nome[TAM_NOME];
    if (autenticar(sock, nome) != 0)
        goto cleanup;

    pthread_mutex_lock(&mutex_clientes);
    snprintf(clientes[indice].nome, TAM_NOME, "%s", nome);
    clientes[indice].estado = EST_ESPERA;
    clientes[indice].par = -1;
    pthread_mutex_unlock(&mutex_clientes);

    printf("[SERVIDOR] %s entrou (slot %d)\n", nome, indice);

    // Tentar emparelhar com outro cliente ja a espera
    tentar_emparelhar(indice);

    // Se ainda sem par, avisar o cliente que aguarda
    pthread_mutex_lock(&mutex_clientes);
    int tenho_par = (clientes[indice].estado == EST_PAR);
    pthread_mutex_unlock(&mutex_clientes);
    if (!tenho_par)
        enviar_str(sock, "[!] A aguardar outro utilizador...\n");

    // Ciclo de chat
    char buffer[TAM_BUFFER];
    char msg[TAM_BUFFER + TAM_NOME + 32];
    int n;

    while ((n = recv_linha(sock, buffer, TAM_BUFFER)) > 0)
    {
        if (strcmp(buffer, "exit") == 0)
            break;

        // cliente confirma que viu o partner sair e quer ser emparelhado com o proximo a chegar.
        if (strcmp(buffer, "[READY]") == 0)
        {
            tentar_emparelhar(indice);
            pthread_mutex_lock(&mutex_clientes);
            int agora_par = (clientes[indice].estado == EST_PAR);
            pthread_mutex_unlock(&mutex_clientes);
            if (!agora_par)
                enviar_str(sock, "[!] A aguardar novo utilizador...\n");
            continue;
        }

        if (strlen(buffer) == 0)
            continue;

        // Verificar se ainda esta em par e quem é
        pthread_mutex_lock(&mutex_clientes);
        int par_idx = -1;
        char nome_meu[TAM_NOME] = {0}, nome_par[TAM_NOME] = {0};
        if (clientes[indice].estado == EST_PAR)
        {
            par_idx = clientes[indice].par;
            snprintf(nome_meu, TAM_NOME, "%s", clientes[indice].nome);
            if (par_idx >= 0)
                snprintf(nome_par, TAM_NOME, "%s", clientes[par_idx].nome);
        }
        pthread_mutex_unlock(&mutex_clientes);

        if (par_idx < 0)
        {
            enviar_str(sock,
                       "[!] Ninguem para conversar de momento. Aguarda.\n");
            continue;
        }

        // Construir mensagem ja com o nome de quem mandou
        snprintf(msg, sizeof(msg), "[%s]: %s\n", nome_meu, buffer);

        pthread_mutex_lock(&mutex_clientes);
        if (clientes[par_idx].estado == EST_PAR &&
            clientes[par_idx].par == indice)
            enviar_str(clientes[par_idx].socket, msg);
        pthread_mutex_unlock(&mutex_clientes);

        guardar_no_historico(nome_meu, nome_par, nome_meu, buffer);
        printf("[SERVIDOR] %s -> %s: %s\n", nome_meu, nome_par, buffer);
    }

cleanup:
    // Encerramento limpo
    desemparelhar(indice); // avisar o par, se existir

    pthread_mutex_lock(&mutex_clientes);
    if (clientes[indice].nome[0])
        printf("[SERVIDOR] %s desligou-se\n", clientes[indice].nome);
    clientes[indice].estado = EST_LIVRE;
    clientes[indice].nome[0] = '\0';
    clientes[indice].par = -1;
    if (clientes[indice].socket >= 0)
    {
        close(clientes[indice].socket);
        clientes[indice].socket = -1;
    }
    pthread_mutex_unlock(&mutex_clientes);

    sem_post(&semaforo_vagas);
    return NULL;
}

// main()

int main(void)
{
    setlocale(LC_ALL, "");
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    garantir_diretorios();
    sem_init(&semaforo_vagas, 0, MAX_CLIENTES);

    for (int i = 0; i < MAX_CLIENTES; i++)
    {
        clientes[i].estado = EST_LIVRE;
        clientes[i].par = -1;
        clientes[i].socket = -1;
    }

    int sock_srv = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_srv < 0)
    {
        perror("socket");
        exit(1);
    }

    int opt = 1;
    setsockopt(sock_srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(PORTA);

    if (bind(sock_srv, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        perror("bind");
        exit(1);
    }
    if (listen(sock_srv, MAX_CLIENTES) < 0)
    {
        perror("listen");
        exit(1);
    }

    printf("=========================================\n");
    printf("   Servidor De Mensagens\n");
    printf("=========================================\n");
    printf("A aguardar ligacoes em :%d ...\n\n", PORTA);

    while (1)
    {
        struct sockaddr_in addr_cli;
        socklen_t len = sizeof(addr_cli);
        int sock_cli = accept(sock_srv,
                              (struct sockaddr *)&addr_cli, &len);
        if (sock_cli < 0)
        {
            perror("accept");
            continue;
        }

        // Reservar vaga via semaforo
        if (sem_trywait(&semaforo_vagas) != 0)
        {
            enviar_str(sock_cli, "[!] Servidor cheio. Tenta mais tarde.\n");
            close(sock_cli);
            printf("[SERVIDOR] Ligacao rejeitada (servidor cheio)\n");
            continue;
        }

        // Encontrar slot livre
        int slot = -1;
        pthread_mutex_lock(&mutex_clientes);
        for (int i = 0; i < MAX_CLIENTES; i++)
        {
            if (clientes[i].estado == EST_LIVRE)
            {
                slot = i;
                clientes[i].socket = sock_cli;
                clientes[i].estado = EST_AUTH;
                clientes[i].par = -1;
                clientes[i].nome[0] = '\0';
                break;
            }
        }
        pthread_mutex_unlock(&mutex_clientes);

        if (slot == -1)
        {
            sem_post(&semaforo_vagas);
            close(sock_cli);
            continue;
        }

        int *p = malloc(sizeof(int));
        if (!p)
        {
            perror("malloc");
            sem_post(&semaforo_vagas);
            pthread_mutex_lock(&mutex_clientes);
            clientes[slot].estado = EST_LIVRE;
            clientes[slot].socket = -1;
            pthread_mutex_unlock(&mutex_clientes);
            close(sock_cli);
            continue;
        }
        *p = slot;

        pthread_t tid;
        if (pthread_create(&tid, NULL, tratar_cliente, p) != 0)
        {
            perror("pthread_create");
            free(p);
            sem_post(&semaforo_vagas);
            pthread_mutex_lock(&mutex_clientes);
            clientes[slot].estado = EST_LIVRE;
            clientes[slot].socket = -1;
            pthread_mutex_unlock(&mutex_clientes);
            close(sock_cli);
        }
        else
        {
            pthread_detach(tid);
        }
    }

    sem_destroy(&semaforo_vagas);
    close(sock_srv);
    return 0;
}

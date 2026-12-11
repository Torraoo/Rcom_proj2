// RCOM 2026/2027 - Lab 2, Parte 1
// Cliente FTP (RFC 959) que descarrega um ficheiro para o diretório atual.
// Uso: ./download ftp://[<user>:<password>@]<host>[:<port>]/<url-path>

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define SERVER_PORT 21

struct url
{
    char *user, *password, *host, *path;
    int port;
};

// Última linha da última resposta do servidor.
static char *reply = NULL;
static size_t reply_size = 0;

static void fail(const char *phase, const char *reason)
{
    fprintf(stderr, "ERRO na fase \"%s\": %s\n", phase, reason);
    exit(1);
}

// Para falhas num comando FTP: o motivo é a resposta do servidor.
static void fail_reply(const char *phase)
{
    fail(phase, reply && *reply ? reply : "o servidor não respondeu");
}

// ---------- URL (RFC 1738) ----------

// Descodifica %XX no próprio buffer.
// Recusa CR, LF e NUL: permitiriam injetar comandos FTP através do URL.
static int url_decode(char *s)
{
    char *out = s;
    for (; *s; s++)
    {
        char c = *s;
        if (c == '%')
        {
            if (!isxdigit((unsigned char)s[1]) || !isxdigit((unsigned char)s[2]))
                return -1;
            char hex[3] = {s[1], s[2], '\0'};
            c = (char)strtol(hex, NULL, 16);
            s += 2;
        }
        if (c == '\r' || c == '\n' || c == '\0')
            return -1;
        *out++ = c;
    }
    *out = '\0';
    return 0;
}

// Parte o URL em campos, alterando o próprio texto.
static int parse_url(char *text, struct url *url)
{
    static char anonymous[] = "anonymous", anonymous_password[] = "anonymous@";

    if (strncmp(text, "ftp://", 6) != 0)
        return -1;
    url->host = text + 6;

    char *slash = strchr(url->host, '/');
    if (slash == NULL)
        return -1;
    *slash = '\0';
    url->path = slash + 1;

    url->user = anonymous;
    url->password = anonymous_password;
    char *at = strrchr(url->host, '@');
    if (at != NULL)
    {
        *at = '\0';
        url->user = url->host;
        url->host = at + 1;
        char *colon = strchr(url->user, ':');
        if (colon == NULL)
            return -1;
        *colon = '\0';
        url->password = colon + 1;
    }

    url->port = SERVER_PORT;
    char *colon = strchr(url->host, ':');
    if (colon != NULL)
    {
        *colon = '\0';
        url->port = atoi(colon + 1);
    }

    if (url_decode(url->user) || url_decode(url->password) || url_decode(url->path))
        return -1;
    size_t len = strlen(url->path);
    if (*url->user == '\0' || *url->host == '\0' || len == 0 || url->path[len - 1] == '/' ||
        url->port < 1 || url->port > 65535)
        return -1;
    return 0;
}

// ---------- Código fornecido: getip.c ----------

// Devolve o IP do host ("a.b.c.d").
static char *getip(char *hostname)
{
    struct hostent *h;

    if ((h = gethostbyname(hostname)) == NULL) {
        herror("gethostbyname()");
        exit(-1);
    }

    printf("Host name  : %s\n", h->h_name);
    printf("IP Address : %s\n", inet_ntoa(*((struct in_addr *) h->h_addr)));

    return inet_ntoa(*((struct in_addr *) h->h_addr));
}

// ---------- Código fornecido: clientTCP.c ----------

// Liga ao servidor e devolve o socket.
static int connect_tcp(char *address, int port)
{
    int sockfd;
    struct sockaddr_in server_addr;

    /*server address handling*/
    bzero((char *) &server_addr, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = inet_addr(address);    /*32 bit Internet address network byte ordered*/
    server_addr.sin_port = htons(port);        /*server TCP port must be network byte ordered */

    /*open a TCP socket*/
    if ((sockfd = socket(AF_INET, SOCK_STREAM, 0)) < 0) {
        perror("socket()");
        exit(-1);
    }
    /*connect to the server*/
    if (connect(sockfd,
                (struct sockaddr *) &server_addr,
                sizeof(server_addr)) < 0) {
        perror("connect()");
        exit(-1);
    }
    return sockfd;
}

static void send_string(int sockfd, char *buf)
{
    size_t bytes;

    /*send a string to the server*/
    bytes = write(sockfd, buf, strlen(buf));
    if (bytes > 0)
        printf("Bytes escritos %ld\n", bytes);
    else {
        perror("write()");
        exit(-1);
    }
}

static void close_tcp(int sockfd)
{
    if (close(sockfd)<0) {
        perror("close()");
        exit(-1);
    }
}

// ---------- FTP (RFC 959) ----------

// Lê uma resposta completa. Devolve o código (p. ex. 220) ou -1.
// Uma resposta com várias linhas começa por "ddd-" e acaba na linha "ddd " com o mesmo código.
static int ftp_read_reply(FILE *control)
{
    char code[4] = "";
    do
    {
        if (getline(&reply, &reply_size, control) < 0)
        {
            if (reply != NULL)
                *reply = '\0';
            return -1;
        }
        reply[strcspn(reply, "\r\n")] = '\0';
        printf("< %s\n", reply);
        if (*code == '\0')
        {
            if (!isdigit((unsigned char)reply[0]) || !isdigit((unsigned char)reply[1]) ||
                !isdigit((unsigned char)reply[2]))
                return -1;
            memcpy(code, reply, 3);
        }
    } while (strncmp(reply, code, 3) != 0 || reply[3] == '-');
    return atoi(code);
}

// Envia um comando e devolve o código da resposta, ou -1.
static int ftp_command(FILE *control, const char *verb, const char *arg)
{
    char line[2048];
    int len = snprintf(line, sizeof(line), "%s%s%s\r\n", verb, *arg ? " " : "", arg);
    if (reply != NULL)
        *reply = '\0';
    if (len >= (int)sizeof(line))
        return -1;

    printf("> %s %s\n", verb, strcmp(verb, "PASS") == 0 ? "****" : arg);
    send_string(fileno(control), line);
    return ftp_read_reply(control);
}

// Extrai IP e porta de "227 ... (h1,h2,h3,h4,p1,p2)" (porta = p1*256 + p2).
static int parse_pasv(const char *text, char ip[16], int *port)
{
    unsigned v[6];
    if (sscanf(text, "227%*[^0-9]%u,%u,%u,%u,%u,%u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6)
        return -1;
    for (int i = 0; i < 6; i++)
        if (v[i] > 255)
            return -1;
    snprintf(ip, 16, "%u.%u.%u.%u", v[0], v[1], v[2], v[3]);
    *port = v[4] * 256 + v[5];
    return 0;
}

// Copia a ligação de dados para o ficheiro até o servidor a fechar. Devolve o número de bytes.
static long long save_file(int data, const char *filename)
{
    FILE *file = fopen(filename, "wb");
    if (file == NULL)
        fail("criar ficheiro local", strerror(errno));

    char buffer[4096];
    long long total = 0;
    ssize_t n;
    while ((n = read(data, buffer, sizeof(buffer))) > 0)
    {
        if (fwrite(buffer, 1, n, file) != (size_t)n)
            fail("escrever ficheiro local", strerror(errno));
        total += n;
    }
    if (n < 0)
        fail("transferência", strerror(errno));
    if (fclose(file) != 0)
        fail("escrever ficheiro local", strerror(errno));
    return total;
}

int main(int argc, char *argv[])
{
    if (argc != 2)
    {
        fprintf(stderr, "Uso: %s ftp://[<user>:<password>@]<host>[:<port>]/<url-path>\n", argv[0]);
        return 1;
    }

    struct url url;
    if (parse_url(argv[1], &url) < 0)
        fail("URL", "esperado ftp://[<user>:<password>@]<host>[:<port>]/<url-path>");

    // DNS
    char *ip = getip(url.host);

    // Ligação de controlo. Sem SIGPIPE: se o servidor a fechar, queremos um erro no envio.
    signal(SIGPIPE, SIG_IGN);
    printf("Ligação de controlo: %s:%d\n", ip, url.port);
    int control_fd = connect_tcp(ip, url.port);
    FILE *control = fdopen(control_fd, "r");
    if (control == NULL)
        fail("ligação de controlo", strerror(errno));
    if (ftp_read_reply(control) != 220)
        fail_reply("ligação de controlo");

    // Autenticação (331 = falta a password)
    int code = ftp_command(control, "USER", url.user);
    if (code == 331)
        code = ftp_command(control, "PASS", url.password);
    if (code != 230)
        fail_reply("autenticação");

    // Modo binário, para os bytes chegarem sem conversões
    if (ftp_command(control, "TYPE", "I") != 200)
        fail_reply("modo binário");

    // Modo passivo: o servidor diz a que IP e porta ligar
    char data_ip[16];
    int data_port;
    if (ftp_command(control, "PASV", "") != 227 || parse_pasv(reply, data_ip, &data_port) < 0)
        fail_reply("modo passivo");
    printf("Ligação de dados: %s:%d\n", data_ip, data_port);
    int data = connect_tcp(data_ip, data_port);

    // Resposta preliminar 1xy: o servidor vai começar a enviar
    if (ftp_command(control, "RETR", url.path) / 100 != 1)
        fail_reply("pedido do ficheiro");

    // O ficheiro local só é criado agora, para um RETR recusado não apagar um que já exista.
    char *slash = strrchr(url.path, '/');
    char *filename = slash ? slash + 1 : url.path;
    long long bytes = save_file(data, filename);
    close_tcp(data);

    // Resposta final 2xy: o servidor confirma que enviou tudo
    if (ftp_read_reply(control) / 100 != 2)
        fail_reply("transferência");

    ftp_command(control, "QUIT", "");
    fclose(control);
    printf("Sucesso: %s (%lld bytes)\n", filename, bytes);
    return 0;
}

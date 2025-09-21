/* Por Prof. Daniel Batista <batista@ime.usp.br>
 * Em 03/8/2025
 *
 * Um código simples de um servidor de eco a ser usado como base para
 * o EP1. Ele recebe uma linha de um cliente e devolve a mesma linha.
 * Teste ele assim depois de compilar:
 *
 * ./redes-servidor-exemplo-ep1 8000
 *
 * Com este comando o servidor ficará escutando por conexões na porta
 * 8000 TCP (Se você quiser fazer o servidor escutar em uma porta
 * menor que 1024 você precisará ser root ou ter as permissões
 * necessárias para rodar o código com 'sudo').
 *
 * Depois conecte no servidor via telnet. Rode em outro terminal:
 *
 * telnet 127.0.0.1 8000
 *
 * Escreva sequências de caracteres seguidas de ENTER. Você verá que o
 * telnet exibe a mesma linha em seguida. Esta repetição da linha é
 * enviada pelo servidor. O servidor também exibe no terminal onde ele
 * estiver rodando as linhas enviadas pelos clientes.
 *
 * Obs.: Você pode conectar no servidor remotamente também. Basta
 * saber o endereço IP remoto da máquina onde o servidor está rodando
 * e não pode haver nenhum firewall no meio do caminho bloqueando
 * conexões na porta escolhida.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <netdb.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <time.h>
#include <unistd.h>
#include <stdbool.h>

/** Para usar o mkfifo() **/
#include <sys/stat.h>
/** Para usar o open e conseguir abrir o pipe **/
#include <fcntl.h>

#define LISTENQ 1
#define MAXDATASIZE 100
#define MAXLINE 4096

// Tipos de pacote (nibble alto do primeiro byte)
enum
{
    MQTT_PKT_CONNECT = 1,
    MQTT_PKT_CONNACK = 2,
    MQTT_PKT_PUBLISH = 3,
    MQTT_PKT_SUBSCRIBE = 8,
    MQTT_PKT_SUBACK = 9,
    MQTT_PKT_PINGREQ = 12,
    MQTT_PKT_PINGRESP = 13,
    MQTT_PKT_DISCONNECT = 14
};

// Visão do cabeçalho fixo já decodificado
typedef struct
{
    uint8_t type;              // 1=CONNECT, 3=PUBLISH, 8=SUBSCRIBE, 12=PINGREQ, 14=DISCONNECT, etc.
    uint8_t flags;             // 4 bits baixos do 1º byte
    uint32_t remaining_length; // VarInt (1..4 bytes)
    size_t header_bytes;       // bytes consumidos do cabeçalho fixo (1 + len(varint))
    // (Opcional) ponteiros derivados se você quiser:
    const uint8_t *var_header; // = buf + header_bytes
    const uint8_t *payload;    // = var_header + (depende do tipo)
} MqttFixedHeader;

static void print_hdr(const MqttFixedHeader *hdr) {
    const char *name;
    switch (hdr->type) {
        case 1:  name = "CONNECT";     break;
        case 3:  name = "PUBLISH";     break;
        case 8:  name = "SUBSCRIBE";   break;
        case 12: name = "PINGREQ";     break;
        case 14: name = "DISCONNECT";  break;
        default: name = "OUTRO";       break;
    }

    printf("[hdr] tipo=%u (%s), flags=0x%X, rem_len=%u, hdr_bytes=%zu\n",
           hdr->type, name, hdr->flags,
           hdr->remaining_length, hdr->header_bytes);

    /* se quiser depurar endereços internos */
    printf("[hdr] var_header=%p, payload=%p\n",
           (void*)hdr->var_header, (void*)hdr->payload);
}


// Decodifica o Variable Byte Integer (Remaining Length).
// Retorna true se decodificou; 'used' recebe quantos bytes do VarInt foram lidos (1..4)
// Falha se buffer curto, VarInt malformado ou >4 bytes.
static inline bool mqtt_varint_decode(const uint8_t *buf, size_t buflen,
                                      uint32_t *out_value, size_t *out_used)
{
    uint32_t multiplier = 1, value = 0;
    size_t i = 0;
    while (true)
    {
        if (i >= buflen || i >= 4)
            return false; // falta byte ou >4 bytes
        uint8_t byte = buf[i++];
        value += (uint32_t)(byte & 0x7F) * multiplier;
        if ((byte & 0x80) == 0)
            break; // fim
        multiplier *= 128;
        if (multiplier > (128 * 128 * 128 * 128u))
            return false; // overflow de proteção
    }
    *out_value = value;
    *out_used = i;
    return true;
}

// Lê o cabeçalho fixo de um buffer possivelmente com mais dados.
// Retorna true se conseguiu decodificar (mesmo que o pacote completo ainda não tenha chegado).
static inline bool mqtt_peek_fixed_header(const uint8_t *buf, size_t len,
                                          MqttFixedHeader *out)
{
    if (len < 2)
        return false; // precisa de pelo menos 1 byte + 1 byte de VarInt potencial
    uint8_t h1 = buf[0];
    uint8_t type = (h1 >> 4) & 0x0F;
    uint8_t flags = h1 & 0x0F;

    uint32_t rem = 0;
    size_t vused = 0;
    if (!mqtt_varint_decode(buf + 1, len - 1, &rem, &vused))
        return false;

    out->type = type;
    out->flags = flags;
    out->remaining_length = rem;
    out->header_bytes = 1 + vused;
    out->var_header = (len >= out->header_bytes) ? (buf + out->header_bytes) : NULL;
    out->payload = NULL; // vai depender do tipo; aqui só identificamos

    return true;
}

// VarInt encode (para Remaining Length e Properties Length)
static inline size_t mqtt_varint_encode(uint8_t *out, size_t cap, uint32_t value)
{
    size_t i = 0;
    do
    {
        if (i >= cap)
            return 0;
        uint8_t byte = value % 128;
        value /= 128;
        if (value)
            byte |= 0x80;
        out[i++] = byte;
    } while (value);
    return i;
}

// ===== Respostas para cada pacote =====

// CONNECT -> CONNACK
void mqtt_send_connack(int fd, bool session_present)
{
    // Variable header v5: [AckFlags(1)][Reason(1)][PropsLen(VarInt=0)]
    // RL = 1 + 1 + 1 = 3
    uint8_t pkt[5];
    size_t i = 0;
    pkt[i++] = 0x20; // CONNACK
    pkt[i++] = 0x03; // Remaining Length = 3
    pkt[i++] = 0x00; // Acknowledge Flags
    pkt[i++] = 0x00; // return Code
    pkt[i++] = 0x00; // properties
    send(fd, pkt, i, 0);
}

// SUBSCRIBE -> SUBACK
// Gera N Reason Codes = 0x00 (Granted QoS 0)

static inline void sendSubAck(int fd, int id)
{
    uint8_t pkt[6];
    pkt[0] = 0x90; // SUBACK
    pkt[1] = 0x04; // RL = 4 (PID + props_len + 1 reason)
    pkt[2] = 0x00; // PID MSB
    pkt[3] = id;   // PID LSB
    pkt[4] = 0x00; // Properties length = 0
    pkt[5] = 0x00; // Reason code = Granted QoS 0
    send(fd, pkt, 6, 0);
}

void mqtt_send_pingresp(int fd)
{
    uint8_t pkt[2] = {0xD0, 0x00};
    send(fd, pkt, sizeof(pkt), 0);
}

// extrai o primeiro tópico de um pacote SUBSCRIBE
// retorna malloc'd string ou NULL se erro.
// caller deve free().
char *get_subscribe_topic(const MqttFixedHeader *hdr,
                          const uint8_t *buf, size_t buflen)
{
    const uint8_t *vh = buf + hdr->header_bytes; // início do var header
    const uint8_t *end = buf + hdr->header_bytes + hdr->remaining_length;

    if (vh + 2 > end)
        return NULL;           // sem Packet Identifier
    const uint8_t *p = vh + 2; // pula Packet Identifier (2 bytes)

    // --- [opcional MQTT v5] Property Length ---
    if (p < end)
    {
        uint32_t prop_len = 0;
        size_t prop_used = 0;
        if (mqtt_varint_decode(p, (size_t)(end - p), &prop_len, &prop_used))
        {
            if (p + prop_used + prop_len <= end)
            {
                p += prop_used + prop_len; // pula propriedades
            }
        }
    }

    // agora payload: primeiro tópico
    if (p + 2 > end)
        return NULL;
    uint16_t tlen = (p[0] << 8) | p[1];
    p += 2;
    if (p + tlen > end)
        return NULL;

    char *topic = malloc(tlen + 1);
    if (!topic)
        return NULL;
    memcpy(topic, p, tlen);
    topic[tlen] = '\0';

    return topic;
}

// Retorna malloc'd string com o tópico do PUBLISH (ou NULL se erro).
char *get_publish_topic(const MqttFixedHeader *hdr,
                        const uint8_t *buf, size_t buflen)
{
    const uint8_t *vh = buf + hdr->header_bytes;
    const uint8_t *end = buf + hdr->header_bytes + hdr->remaining_length;

    if (vh + 2 > end)
        return NULL;
    uint16_t tlen = (vh[0] << 8) | vh[1];
    const uint8_t *tptr = vh + 2;
    if (tptr + tlen > end)
        return NULL;

    char *topic = malloc(tlen + 1);
    if (!topic)
        return NULL;
    memcpy(topic, tptr, tlen);
    topic[tlen] = '\0';
    return topic;
}

/************************************************************************
 * Código do pipe
 ************************************************************************/

int contadorDePipes = -1;

static inline char *make_fifo_name(const char *topico, int num)
{
    // printf("acessando /tmp/ep.%s.%04d.pipe\n", topico, num);
    // calcula o tamanho necessário: "/tmp/ep." + topico + "." + num + ".pipe"
    int len = snprintf(NULL, 0, "/tmp/ep/%s.%04d.pipe", topico, num);
    char *buf = malloc(len + 1); // +1 pro terminador '\0'
    if (!buf)
        return NULL;

    snprintf(buf, len + 1, "/tmp/ep.%s.%04d.pipe", topico, num);
    return buf; // lembre de dar free()
}

static void ensure_topics_dir(void)
{
    if (system("rm -rf /tmp/ep && mkdir -p /tmp/ep") != 0)
    {
        perror("falha ao recriar /tmp/ep");
    }
}

int main(int argc, char **argv)
{
    /* Os sockets. Um que será o socket que vai escutar pelas conexões
     * e o outro que vai ser o socket específico de cada conexão
     */
    int listenfd, connfd;
    /* Informações sobre o socket (endereço e porta) ficam nesta struct
     */
    struct sockaddr_in servaddr;
    /* Retorno da função fork para saber quem é o processo filho e
     * quem é o processo pai
     */
    pid_t childpid;
    /* Armazena linhas recebidas do cliente
     */
    char recvline[MAXLINE + 1];
    /* Armazena o tamanho da string lida do cliente
     */
    ssize_t n;

    // limpa o diretorio q tem os pipes antigos
    ensure_topics_dir();

    if (argc != 2)
    {
        fprintf(stderr, "Uso: %s <Porta>\n", argv[0]);
        fprintf(stderr, "Vai rodar um servidor de echo na porta <Porta> TCP\n");
        exit(1);
    }

    /* Criação de um socket. É como se fosse um descritor de arquivo.
     * É possível fazer operações como read, write e close. Neste caso o
     * socket criado é um socket IPv4 (por causa do AF_INET), que vai
     * usar TCP (por causa do SOCK_STREAM), já que o MQTT funciona sobre
     * TCP, e será usado para uma aplicação convencional sobre a Internet
     * (por causa do número 0)
     */
    if ((listenfd = socket(AF_INET, SOCK_STREAM, 0)) == -1)
    {
        perror("socket :(\n");
        exit(2);
    }

    /* Agora é necessário informar os endereços associados a este
     * socket. É necessário informar o endereço / interface e a porta,
     * pois mais adiante o socket ficará esperando conexões nesta porta
     * e neste(s) endereços. Para isso é necessário preencher a struct
     * servaddr. É necessário colocar lá o tipo de socket (No nosso
     * caso AF_INET porque é IPv4), em qual endereço / interface serão
     * esperadas conexões (Neste caso em qualquer uma -- INADDR_ANY) e
     * qual a porta. Neste caso será a porta que foi passada como
     * argumento no shell (atoi(argv[1])). No caso do servidor MQTT,
     * utilize a porta padrão do protocolo que você deve descobrir
     * lendo a especificaçao dele ou capturando os pacotes de conexões
     * ao mosquitto com o Wireshark
     */
    bzero(&servaddr, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    servaddr.sin_port = htons(atoi(argv[1]));
    if (bind(listenfd, (struct sockaddr *)&servaddr, sizeof(servaddr)) == -1)
    {
        perror("bind :(\n");
        exit(3);
    }

    /* Como este código é o código de um servidor, o socket será um
     * socket que escutará por conexões. Para isto é necessário chamar
     * a função listen que define que este é um socket de servidor que
     * ficará esperando por conexões nos endereços definidos na função
     * bind.
     */
    if (listen(listenfd, LISTENQ) == -1)
    {
        perror("listen :(\n");
        exit(4);
    }

    printf("[Servidor no ar. Aguardando conexões na porta %s]\n", argv[1]);
    printf("[Para finalizar, pressione CTRL+c ou rode um kill ou killall]\n");

    /* O servidor no final das contas é um loop infinito de espera por
     * conexões e processamento de cada uma individualmente
     */
    for (;;)
    {
        /* O socket inicial que foi criado é o socket que vai aguardar
         * pela conexão na porta especificada. Mas pode ser que existam
         * diversos clientes conectando no servidor. Por isso deve-se
         * utilizar a função accept. Esta função vai retirar uma conexão
         * da fila de conexões que foram aceitas no socket listenfd e
         * vai criar um socket específico para esta conexão. O descritor
         * deste novo socket é o retorno da função accept.
         */
        if ((connfd = accept(listenfd, (struct sockaddr *)NULL, NULL)) == -1)
        {
            perror("accept :(\n");
            exit(5);
        }

        /* Agora o servidor precisa tratar este cliente de forma
         * separada. Para isto é criado um processo filho usando a
         * função fork. O processo vai ser uma cópia deste. Depois da
         * função fork, os dois processos (pai e filho) estarão no mesmo
         * ponto do código, mas cada um terá um PID diferente. Assim é
         * possível diferenciar o que cada processo terá que fazer. O
         * filho tem que processar a requisição do cliente. O pai tem
         * que voltar no loop para continuar aceitando novas conexões.
         * Se o retorno da função fork for zero, é porque está no
         * processo filho.
         */
        contadorDePipes++;
        if ((childpid = fork()) == 0)
        {
            /**** PROCESSO FILHO ****/
            printf("[Uma conexão aberta: %d]\n",contadorDePipes);
            /* Já que está no processo filho, não precisa mais do socket
             * listenfd. Só o processo pai precisa deste socket.
             */
            close(listenfd);

            /* Agora pode ler do socket e escrever no socket. Isto tem
             * que ser feito em sincronia com o cliente. Não faz sentido
             * ler sem ter o que ler. Ou seja, neste caso está sendo
             * considerado que o cliente vai enviar algo para o servidor.
             * O servidor vai processar o que tiver sido enviado e vai
             * enviar uma resposta para o cliente (Que precisará estar
             * esperando por esta resposta)
             */

            /* ========================================================= */
            /* ========================================================= */
            /*                         EP1 INÍCIO                        */
            /* ========================================================= */
            /* ========================================================= */
            /* TODO: É esta parte do código que terá que ser modificada
             * para que este servidor consiga interpretar comandos MQTT
             */

            size_t used = 0;

            for (;;)
            {
                /* acumula bytes do socket em recvline[used..] */
                ssize_t r = read(connfd, recvline + used, MAXLINE - used);
                if (r == 0)
                {
                    printf("[filho %d] socket fechou (EOF)\n", contadorDePipes);
                    break;
                }
                if (r < 0)
                {
                    if (errno == EINTR)
                        continue;
                    perror("read(connfd)");
                    break;
                }
                used += (size_t)r;

                /* parse 0..N pacotes completos já presentes em recvline[0..used) */
                size_t off = 0;
                for (;;)
                {
                    MqttFixedHeader hdr;
                    if (!mqtt_peek_fixed_header((uint8_t *)recvline + off, used - off, &hdr))
                    {
                        /* header incompleto: esperar mais dados */
                        break;
                    }

                    //print_hdr(&hdr); // depuração

                    size_t pkt_len = hdr.header_bytes + (size_t)hdr.remaining_length;

                    if (pkt_len > (size_t)MAXLINE)
                    {
                        printf("[filho %d] pacote MQTT (len=%zu) > MAXLINE (%d). Abortando.\n",
                               contadorDePipes, pkt_len, MAXLINE);
                        goto fim;
                    }
                    if ((used - off) < pkt_len)
                    {
                        /* pacote ainda incompleto: esperar próximo read */
                        break;
                    }

                    /* ---- Temos 1 PACOTE COMPLETO começando em recvline+off ---- */
                    const uint8_t *recvline_pkt = (const uint8_t *)recvline + off; /* alias p/ início do pacote */
                    ssize_t n_pkt = (ssize_t)pkt_len;                              /* alias p/ tamanho do pacote */

                    
                    // /* hexdump do pacote */
                    // printf("[filho %d] dump pacote (%zd bytes):", contadorDePipes, n_pkt);
                    // for (ssize_t i = 0; i < n_pkt; i++)
                    //     printf(" %02X", recvline_pkt[i]);
                    // printf("\n");
                    

                    // printf("[filho %d] decodificado: tipo=%u (%s), flags=%u, rem_len=%u, hdr_bytes=%zu\n",
                    //        contadorDePipes,
                    //        hdr.type,
                    //        (hdr.type == MQTT_PKT_CONNECT ? "CONNECT" : hdr.type == MQTT_PKT_PUBLISH  ? "PUBLISH"
                    //                                                : hdr.type == MQTT_PKT_SUBSCRIBE  ? "SUBSCRIBE"
                    //                                                : hdr.type == MQTT_PKT_PINGREQ    ? "PINGREQ"
                    //                                                : hdr.type == MQTT_PKT_DISCONNECT ? "DISCONNECT"
                    //                                                                                  : "OUTRO"),
                    //        hdr.flags, hdr.remaining_length, hdr.header_bytes);

                    switch (hdr.type)
                    {

                    case MQTT_PKT_SUBSCRIBE:
                    {
                        /* valida pacote completo */
                        size_t need = hdr.header_bytes + hdr.remaining_length; /* +2 = Packet Identifier */
                        if ((size_t)n_pkt < need)
                        {
                            printf("[filho %d] SUBSCRIBE incompleto (esperado >= %zu, recebi %zd)\n",
                                   contadorDePipes, need, n_pkt);
                            break;
                        }

                        const uint8_t *vh = recvline_pkt + hdr.header_bytes;
                        uint16_t pid = (uint16_t)(vh[0] << 8) | (uint16_t)vh[1];
                        // printf("[filho %d] SUBSCRIBE packet_id=%u\n", contadorDePipes, pid);

                        /* extrai tópico a partir do pacote */
                        char *topic = get_subscribe_topic(&hdr, recvline_pkt, (size_t)n_pkt);
                        if (!topic)
                        {
                            printf("[filho %d] SUBSCRIBE: não consegui extrair tópico\n", contadorDePipes);
                            break;
                        }
                        // printf("[filho %d] SUBSCRIBE tópico=\"%s\"\n", contadorDePipes, topic);

                        /* cria FIFO /tmp/ep.<topico>.<idx>.pipe  (idx = próximo) */
                        int idx = contadorDePipes + 1;
                        char *fifo_path = make_fifo_name(topic, idx);
                        if (!fifo_path)
                        {
                            free(topic);
                            perror("make_fifo_name");
                            break;
                        }

                        if (mkfifo(fifo_path, 0644) == -1 && errno != EEXIST)
                        {
                            perror("mkfifo");
                            free(fifo_path);
                            free(topic);
                            break;
                        }

                        /* envia SUBACK antes de bloquear */
                        // printf("[filho %d] enviando SUBACK pid=%u\n", contadorDePipes, pid);
                        sendSubAck(connfd, pid);

                        // printf("[filho %d] aguardando writers no FIFO %s...\n", contadorDePipes, fifo_path);

                        for (;;)
                        {
                            int rfd = open(fifo_path, O_RDONLY); /* bloqueia até um writer abrir */
                            if (rfd < 0)
                            {
                                if (errno == EINTR)
                                    continue;
                                perror("open fifo (reader)");
                                break; /* sai do subscribe */
                            }
                            // printf("[filho %d] FIFO %s aberto para leitura\n", contadorDePipes, fifo_path);

                            char fbuf[MAXLINE];
                            for (;;)
                            {
                                ssize_t m = read(rfd, fbuf, sizeof fbuf); /* BLOQUEIA aguardando dados */
                                if (m > 0)
                                {
                                    ssize_t off2 = 0;
                                    while (off2 < m)
                                    {
                                        ssize_t s = send(connfd, fbuf + off2, (size_t)(m - off2), MSG_NOSIGNAL);
                                        if (s <= 0)
                                        {
                                            // printf("[filho %d] send() falhou; encerrando conexão\n", contadorDePipes);
                                            close(rfd);
                                            free(fifo_path);
                                            free(topic);
                                            goto fim;
                                        }
                                        off2 += s;
                                    }
                                }
                                else if (m == 0)
                                {
                                    /* todos os writers fecharam → volta ao open() (bloquear de novo) */
                                    // printf("[filho %d] EOF no FIFO %s; aguardando novo writer...\n", contadorDePipes, fifo_path);
                                    close(rfd);
                                    break;
                                }
                                else
                                {
                                    if (errno == EINTR)
                                        continue;
                                    perror("read FIFO");
                                    close(rfd);
                                    break;
                                }
                            }
                        }

                        /* mantém o FIFO; só libera strings */
                        free(fifo_path);
                        free(topic);
                        break;
                    }

                    case MQTT_PKT_PUBLISH:
                    {
                        size_t need = hdr.header_bytes + hdr.remaining_length;
                        if ((size_t)n_pkt < need)
                        {
                            printf("[filho %d] PUBLISH incompleto (esperado %zu, recebi %zd)\n",
                                   contadorDePipes, need, n_pkt);
                            break;
                        }

                        char *topic = get_publish_topic(&hdr, recvline_pkt, (size_t)n_pkt);
                        if (!topic)
                        {
                            printf("[filho %d] PUBLISH: tópico não extraído\n", contadorDePipes);
                            break;
                        }
                        // printf("[filho %d] PUBLISH tópico=\"%s\" (%zd bytes)\n", contadorDePipes, topic, n_pkt);

                        for (int i = 0; i <= contadorDePipes; i++)
                        {
                            char *fp = make_fifo_name(topic, i);
                            if (!fp)
                                continue;

                            int wfd = open(fp, O_WRONLY | O_NONBLOCK);
                            if (wfd >= 0)
                            {
                                ssize_t sent = 0;
                                while ((size_t)sent < (size_t)n_pkt)
                                {
                                    ssize_t w = write(wfd, recvline_pkt + sent, (size_t)n_pkt - (size_t)sent);
                                    if (w <= 0)
                                    {
                                        if (errno == EINTR)
                                            continue;
                                        break;
                                    }
                                    sent += w;
                                }
                                // printf("[filho %d] escrevi %zd/%zd bytes no FIFO %s\n",
                                //        contadorDePipes, sent, n_pkt, fp);
                                close(wfd);
                            }
                            free(fp);
                        }
                        free(topic);
                        break;
                    }

                    case MQTT_PKT_PINGREQ:
                        // printf("[filho %d] PINGREQ -> PINGRESP\n", contadorDePipes);
                        mqtt_send_pingresp(connfd);
                        break;

                    case MQTT_PKT_CONNECT:
                        // printf("[filho %d] CONNECT -> CONNACK\n", contadorDePipes);
                        mqtt_send_connack(connfd, false);
                        break;

                    case MQTT_PKT_DISCONNECT:
                        // printf("[filho %d] DISCONNECT\n", contadorDePipes);
                        goto fim;

                    default:
                        // printf("[filho %d] tipo=%u não tratado\n", contadorDePipes, hdr.type);
                        break;
                    }

                    /* avança para tentar mais pacotes dentro do mesmo buffer */
                    off += pkt_len;
                    if (off == used)
                        break;
                }

                /* compacta: move o restante (possível pacote parcial) para o início */
                if (off > 0)
                {
                    memmove(recvline, recvline + off, used - off);
                    used -= off;
                }

                /* defesa: buffer lotado sem fechar um pacote → provável framing errado */
                if (used == (size_t)MAXLINE)
                {
                    printf("[filho %d] buffer cheio sem fechar um pacote MQTT. Fechando.\n", contadorDePipes);
                    break;
                }
            }

        /* ========================================================= */
        /* ========================================================= */
        /*                         EP1 FIM                           */
        /* ========================================================= */
        /* ========================================================= */

        /* Após ter feito toda a troca de informação com o cliente,
         * pode finalizar o processo filho
         */
        fim:;
            printf("[Uma conexão fechada: %d]\n", contadorDePipes);
            exit(0);
        }
        else
            /**** PROCESSO PAI ****/
            /* Se for o pai, a única coisa a ser feita é fechar o socket
             * connfd (ele é o socket do cliente específico que será tratado
             * pelo processo filho)
             */
            close(connfd);
    }
    exit(0);
}

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/* Port BEUIP écouté par le serveur. */
#define BEUIP_PORT 9998

/* Signature fixe du protocole. */
#define BEUIP_TAG "BEUIP"

/* Adresse de broadcast utilisée pour annoncer sa présence. */
#define BROADCAST_IP "192.168.88.255"

/* Taille maximale d'un message traité localement. */
#define BUFFER_SIZE 1024

/* Nombre maximal de correspondants mémorisés. */
#define MAX_PEERS 255

/* Adresse locale utilisée pour représenter le serveur lui-même. */
#define LOCAL_IP "127.0.0.1"

/*
 * Codes du protocole BEUIP :
 * 0 : départ
 * 1 : bonjour / présence
 * 2 : accusé de réception
 * 3 : demande de liste
 * 4 : message privé
 * 5 : message à tous
 * 9 : texte transféré
 */
enum beuip_code {
    CODE_QUIT = '0',
    CODE_HELLO = '1',
    CODE_ACK = '2',
    CODE_LIST = '3',
    CODE_PRIVATE = '4',
    CODE_ALL = '5',
    CODE_TEXT = '9'
};

/* Une entrée de la table des pairs : IP + pseudo. */
struct peer_entry {
    char ip[16];
    char pseudo[256];
};

/* Table des machines/pseudos connus. */
static struct peer_entry peer_table[MAX_PEERS];
static int peer_count = 0;

/* Socket du serveur et drapeau d'arrêt. */
static int server_socket_fd = -1;
static int stop_server = 0;

/* Pseudo local passé en argument au lancement. */
static char local_pseudo[256];

/* Met une structure sockaddr_in à zéro. */
static void clear_socket_addr(struct sockaddr_in *addr)
{
    memset(addr, 0, sizeof(*addr));
}

/* Remet un tampon à zéro. */
static void clear_buffer(char *buffer, size_t size)
{
    memset(buffer, 0, size);
}

/* Longueur d'une chaîne sous forme de int. */
static int text_length(const char *text)
{
    return (int)strlen(text);
}

/* Affiche une erreur puis quitte. */
static void fail_and_exit(const char *message, int code)
{
    perror(message);
    exit(code);
}

/*
 * Convertit une adresse IPv4 (en ordre hôte) en chaîne "a.b.c.d".
 * Le buffer est statique, donc il est réécrit à chaque appel.
 */
static char *ip_from_host_order(unsigned long value)
{
    static char buffer[16];
    sprintf(buffer, "%u.%u.%u.%u", (unsigned int)((value >> 24) & 255U),
            (unsigned int)((value >> 16) & 255U),
            (unsigned int)((value >> 8) & 255U),
            (unsigned int)(value & 255U));
    return buffer;
}

/*
 * Détermine si une requête vient de 127.0.0.1.
 * Les commandes internes ne sont acceptées que depuis la machine locale.
 */
static int is_local_request(const struct sockaddr_in *sender)
{
    return ntohl(sender->sin_addr.s_addr) == 0x7F000001UL;
}

/* Vérifie qu'un message tient dans le buffer local. */
static int enough_room(int needed)
{
    return needed <= BUFFER_SIZE;
}

/* Copie sécurisée d'une chaîne. */
static void copy_string(char *dst, size_t size, const char *src)
{
    snprintf(dst, size, "%s", src);
}

/* Cherche une entrée exacte (IP + pseudo). */
static int peer_index_by_pair(const char *ip, const char *pseudo)
{
    int index;

    for (index = 0; index < peer_count; index++)
        if (!strcmp(peer_table[index].ip, ip) && !strcmp(peer_table[index].pseudo, pseudo))
            return index;
    return -1;
}

/* Cherche une entrée à partir de l'IP. */
static int peer_index_by_ip(const char *ip)
{
    int index;

    for (index = 0; index < peer_count; index++)
        if (!strcmp(peer_table[index].ip, ip))
            return index;
    return -1;
}

/* Cherche une entrée à partir du pseudo. */
static int peer_index_by_pseudo(const char *pseudo)
{
    int index;

    for (index = 0; index < peer_count; index++)
        if (!strcmp(peer_table[index].pseudo, pseudo))
            return index;
    return -1;
}

/* Ajoute un pair s'il n'est pas déjà présent. */
static void add_peer(const char *ip, const char *pseudo)
{
    if (peer_count >= MAX_PEERS)
        return;
    if (peer_index_by_pair(ip, pseudo) != -1)
        return;

    copy_string(peer_table[peer_count].ip, sizeof(peer_table[peer_count].ip), ip);
    copy_string(peer_table[peer_count].pseudo, sizeof(peer_table[peer_count].pseudo), pseudo);
    peer_count++;
}

/* Supprime un pair de la table. */
static void remove_peer(const char *ip, const char *pseudo)
{
    int index;

    index = peer_index_by_pair(ip, pseudo);
    if (index == -1)
        return;

    while (index + 1 < peer_count) {
        peer_table[index] = peer_table[index + 1];
        index++;
    }
    peer_count--;
}

/* Affiche la table des présents. */
static void print_table(void)
{
    int index;

    printf("----- presents (%d) -----\n", peer_count);
    for (index = 0; index < peer_count; index++)
        printf("%3d : %-15s %s\n", index + 1,
               peer_table[index].ip, peer_table[index].pseudo);
    printf("-------------------------\n");
}

/* Vérifie que le code reçu est connu. */
static int valid_code(char code)
{
    return code == CODE_QUIT || code == CODE_HELLO || code == CODE_ACK ||
           code == CODE_LIST || code == CODE_PRIVATE || code == CODE_ALL ||
           code == CODE_TEXT;
}

/* Vérifie l'en-tête complet : taille mini, code valide, tag BEUIP. */
static int valid_header(const char *buffer, int size)
{
    if (size < 6)
        return 0;
    if (!valid_code(buffer[0]))
        return 0;
    return memcmp(buffer + 1, BEUIP_TAG, 5) == 0;
}

/* Taille totale d'un message simple [code][BEUIP][texte\0]. */
static int simple_message_size(const char *text)
{
    return 6 + text_length(text) + 1;
}

/* Construit un message simple. */
static int build_simple_message(char *buffer, char code, const char *text)
{
    int size;

    size = simple_message_size(text);
    if (!enough_room(size))
        return -1;

    buffer[0] = code;
    memcpy(buffer + 1, BEUIP_TAG, 5);
    memcpy(buffer + 6, text, (size_t)(size - 6));
    return size;
}

/* Prépare une adresse IP cible donnée. */
static void set_target(struct sockaddr_in *target, const char *ip)
{
    clear_socket_addr(target);
    target->sin_family = AF_INET;
    target->sin_port = htons(BEUIP_PORT);
    target->sin_addr.s_addr = inet_addr(ip);
}

/* Envoie un buffer à une IP précise. */
static void send_buffer_to(int socket_fd, const char *ip,
                           const char *buffer, int size)
{
    struct sockaddr_in target;

    set_target(&target, ip);
    if (sendto(socket_fd, buffer, (size_t)size, 0,
               (struct sockaddr *)&target, sizeof(target)) == -1)
        perror("sendto");
}

/* Réponse directe au socket émetteur. */
static void send_reply_to_sender(int socket_fd, const struct sockaddr_in *sender,
                                 const char *buffer, int size)
{
    socklen_t sender_size;

    sender_size = (socklen_t)sizeof(*sender);
    if (sendto(socket_fd, buffer, (size_t)size, 0,
               (const struct sockaddr *)sender, sender_size) == -1)
        perror("sendto");
}

/* Construit puis envoie un message simple à une IP. */
static void send_simple_to_ip(int socket_fd, const char *ip,
                              char code, const char *text)
{
    char buffer[BUFFER_SIZE + 1];
    int size;

    size = build_simple_message(buffer, code, text);
    if (size == -1)
        return;
    send_buffer_to(socket_fd, ip, buffer, size);
}

/* Envoie un HELLO ou QUIT en broadcast. */
static void send_hello_broadcast(int socket_fd, char code, const char *pseudo)
{
    send_simple_to_ip(socket_fd, BROADCAST_IP, code, pseudo);
}

/* Trace de debug si TRACE est activé à la compilation. */
static void trace_presence(const char *label, const char *pseudo, const char *ip)
{
#ifdef TRACE
    printf("%s : %s (%s)\n", label, pseudo, ip);
#else
    (void)label;
    (void)pseudo;
    (void)ip;
#endif
}

/* Enregistre un pseudo distant s'il ne s'agit pas du pseudo local. */
static void store_remote_pseudo(const char *ip, const char *pseudo)
{
    if (strcmp(pseudo, local_pseudo))
        add_peer(ip, pseudo);
}

/* Gère un message de départ. */
static void handle_quit_message(const char *ip, const char *pseudo)
{
    remove_peer(ip, pseudo);
    trace_presence("depart", pseudo, ip);
}

/* Envoie un accusé de réception avec le pseudo local. */
static void send_acknowledgement(int socket_fd, const struct sockaddr_in *sender)
{
    char buffer[BUFFER_SIZE + 1];
    int size;

    size = build_simple_message(buffer, CODE_ACK, local_pseudo);
    if (size == -1)
        return;
    send_reply_to_sender(socket_fd, sender, buffer, size);
}

/* Gère un HELLO : mémorise le pair puis répond par ACK. */
static void handle_hello_message(int socket_fd, const struct sockaddr_in *sender,
                                 const char *ip, const char *pseudo)
{
    store_remote_pseudo(ip, pseudo);
    trace_presence("presence", pseudo, ip);
    send_acknowledgement(socket_fd, sender);
}

/* Gère un ACK reçu. */
static void handle_ack_message(const char *ip, const char *pseudo)
{
    store_remote_pseudo(ip, pseudo);
    trace_presence("accuse", pseudo, ip);
}

/* Message affiché si le pseudo cible n'existe pas. */
static void print_unknown_pseudo(const char *pseudo)
{
    printf("Pseudo inconnu : %s\n", pseudo);
}

/*
 * Transmet un message privé :
 * le serveur local reçoit une commande interne, puis transforme cela
 * en vrai message réseau CODE_TEXT vers l'IP du destinataire.
 */
static void forward_private_message(int socket_fd,
                                    const char *pseudo, const char *text)
{
    int index;

    index = peer_index_by_pseudo(pseudo);
    if (index == -1) {
        print_unknown_pseudo(pseudo);
        return;
    }
    send_simple_to_ip(socket_fd, peer_table[index].ip, CODE_TEXT, text);
}

/* Vrai si l'entrée de table n'est pas le pseudo local. */
static int is_not_local_pseudo(int index)
{
    return strcmp(peer_table[index].pseudo, local_pseudo) != 0;
}

/* Envoie un message à tous les pairs distants connus. */
static void forward_all_message(int socket_fd, const char *text)
{
    int index;

    for (index = 0; index < peer_count; index++)
        if (is_not_local_pseudo(index))
            send_simple_to_ip(socket_fd, peer_table[index].ip, CODE_TEXT, text);
}

/* Affiche un texte reçu. */
static void print_text_message(const char *ip, const char *text)
{
    int index;

    index = peer_index_by_ip(ip);
    if (index == -1)
        printf("Message recu d'une IP inconnue (%s) : %s\n", ip, text);
    else
        printf("Message de %s : %s\n", peer_table[index].pseudo, text);
}

/* Vérifie qu'une commande interne vient bien de la machine locale. */
static int local_command_allowed(const struct sockaddr_in *sender)
{
    if (is_local_request(sender))
        return 1;
    printf("Commande refusee : source non locale\n");
    return 0;
}

/* Premier texte utile après [code][BEUIP]. */
static const char *payload_text(const char *buffer)
{
    return buffer + 6;
}

/* Deuxième texte utile dans un message double. */
static const char *second_payload_text(const char *buffer)
{
    return payload_text(buffer) + strlen(payload_text(buffer)) + 1U;
}

/*
 * Gère les commandes internes locales :
 * LIST, PRIVATE, ALL.
 */
static void handle_local_command(int socket_fd, const struct sockaddr_in *sender,
                                 const char *buffer)
{
    if (!local_command_allowed(sender))
        return;

    if (buffer[0] == CODE_LIST)
        print_table();
    if (buffer[0] == CODE_PRIVATE)
        forward_private_message(socket_fd, payload_text(buffer), second_payload_text(buffer));
    if (buffer[0] == CODE_ALL)
        forward_all_message(socket_fd, payload_text(buffer));
}

/* Demande l'arrêt de la boucle serveur. */
static void request_server_stop(void)
{
    stop_server = 1;
}

/*
 * Gère la commande locale QUIT :
 * diffusion d'un départ, puis arrêt du serveur.
 */
static void handle_local_quit_request(int socket_fd, const struct sockaddr_in *sender,
                                      const char *buffer)
{
    if (!local_command_allowed(sender))
        return;
    send_hello_broadcast(socket_fd, CODE_QUIT, payload_text(buffer));
    request_server_stop();
}

/* Gère les vrais messages réseau venant de pairs distants. */
static void handle_remote_message(int socket_fd, const struct sockaddr_in *sender,
                                  const char *ip, const char *buffer)
{
    if (buffer[0] == CODE_QUIT)
        handle_quit_message(ip, payload_text(buffer));
    if (buffer[0] == CODE_HELLO)
        handle_hello_message(socket_fd, sender, ip, payload_text(buffer));
    if (buffer[0] == CODE_ACK)
        handle_ack_message(ip, payload_text(buffer));
    if (buffer[0] == CODE_TEXT)
        print_text_message(ip, payload_text(buffer));
}

/* Répartit le message selon son type et sa provenance. */
static void dispatch_message(int socket_fd, const struct sockaddr_in *sender,
                             const char *buffer, const char *ip)
{
    if (buffer[0] == CODE_LIST || buffer[0] == CODE_PRIVATE || buffer[0] == CODE_ALL)
        handle_local_command(socket_fd, sender, buffer);
    else if (buffer[0] == CODE_QUIT && is_local_request(sender))
        handle_local_quit_request(socket_fd, sender, buffer);
    else
        handle_remote_message(socket_fd, sender, ip, buffer);
}

/* Crée la socket UDP du serveur. */
static int create_udp_socket(void)
{
    int socket_fd;

    socket_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_fd == -1)
        fail_and_exit("socket", 2);
    return socket_fd;
}

/* Autorise l'envoi en broadcast sur la socket. */
static void enable_broadcast(int socket_fd)
{
    int yes;

    yes = 1;
    if (setsockopt(socket_fd, SOL_SOCKET, SO_BROADCAST,
                   &yes, sizeof(yes)) == -1)
        fail_and_exit("setsockopt", 3);
}

/* Lie la socket au port BEUIP sur toutes les interfaces. */
static void bind_server_socket(int socket_fd)
{
    struct sockaddr_in server_addr;

    set_target(&server_addr, "0.0.0.0");
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(socket_fd, (struct sockaddr *)&server_addr,
             sizeof(server_addr)) == -1)
        fail_and_exit("bind", 4);
}

/* Ignore Ctrl+C dans cette version. */
static void install_signal_handler(void)
{
    signal(SIGINT, SIG_IGN);
}

/* Affiche le message de démarrage. */
static void print_start_message(void)
{
    printf("Serveur BEUIP sur le port %d\n", BEUIP_PORT);
    printf("Pseudo local : %s\n", local_pseudo);
}

/*
 * Initialise le serveur :
 * - mémorise le pseudo local
 * - s'ajoute à la table des pairs
 * - crée la socket
 * - active le broadcast
 * - fait le bind
 * - installe le gestionnaire de signal
 */
static void init_server(const char *pseudo)
{
    copy_string(local_pseudo, sizeof(local_pseudo), pseudo);
    add_peer(LOCAL_IP, local_pseudo);
    server_socket_fd = create_udp_socket();
    enable_broadcast(server_socket_fd);
    bind_server_socket(server_socket_fd);
    install_signal_handler();
}

/* Reçoit un datagramme. */
static int receive_message(struct sockaddr_in *sender, char *buffer)
{
    socklen_t sender_size;
    int size;

    sender_size = (socklen_t)sizeof(*sender);
    size = (int)recvfrom(server_socket_fd, buffer, BUFFER_SIZE, 0,
                         (struct sockaddr *)sender, &sender_size);
    if (size == -1)
        perror("recvfrom");
    return size;
}

/* Reçoit puis traite un seul message valide. */
static void process_one_message(void)
{
    struct sockaddr_in sender;
    char buffer[BUFFER_SIZE + 1];
    int size;

    clear_buffer(buffer, sizeof(buffer));
    size = receive_message(&sender, buffer);
    if (size <= 0 || !valid_header(buffer, size))
        return;

    dispatch_message(server_socket_fd, &sender, buffer,
                     ip_from_host_order(ntohl(sender.sin_addr.s_addr)));
}

/* Boucle principale du serveur. */
static void run_server_loop(void)
{
    while (!stop_server)
        process_one_message();
}

/* Ferme la socket proprement. */
static void close_server_socket(void)
{
    if (server_socket_fd != -1)
        close(server_socket_fd);
}

/* Vérifie qu'on a bien : ./servbeuip pseudo */
static void check_argument_count(int argc, char **argv)
{
    if (argc == 2)
        return;
    fprintf(stderr, "usage : %s pseudo\n", argv[0]);
    exit(1);
}

/*
 * Programme principal :
 * 1) vérifie le pseudo local
 * 2) initialise le serveur
 * 3) affiche les infos de démarrage
 * 4) diffuse sa présence
 * 5) entre dans la boucle de réception
 */
int main(int argc, char **argv)
{
    check_argument_count(argc, argv);
    init_server(argv[1]);
    print_start_message();
    send_hello_broadcast(server_socket_fd, CODE_HELLO, local_pseudo);
    run_server_loop();
    close_server_socket();
    return 0;
}

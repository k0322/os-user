#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/*
 * Port utilisé par le protocole BEUIP.
 * Le client envoie toujours ses datagrammes vers ce port.
 */
#define BEUIP_PORT 9998

/*
 * Signature fixe du protocole : chaque message contient le tag "BEUIP"
 * juste après le code de commande.
 */
#define BEUIP_TAG "BEUIP"

/*
 * Taille maximale du tampon local utilisé pour construire les messages.
 */
#define BUFFER_SIZE 1024

/*
 * Ici le client envoie au serveur local, donc 127.0.0.1.
 */
#define LOCAL_IP "127.0.0.1"

/*
 * Codes des commandes BEUIP utilisées par ce client :
 * 0 : quitter
 * 3 : demander la liste des présents
 * 4 : message privé
 * 5 : message à tous
 */
enum beuip_code {
    CODE_QUIT = '0',
    CODE_LIST = '3',
    CODE_PRIVATE = '4',
    CODE_ALL = '5'
};

/*
 * Met la structure sockaddr_in à zéro pour éviter les valeurs indéfinies.
 */
static void clear_socket_addr(struct sockaddr_in *addr)
{
    memset(addr, 0, sizeof(*addr));
}

/*
 * Retourne la longueur d'un texte sous forme de int.
 */
static int text_length(const char *text)
{
    return (int)strlen(text);
}

/*
 * Affiche une erreur, ferme la socket puis termine le programme.
 */
static void fail_send(int socket_fd, const char *message, int code)
{
    perror(message);
    close(socket_fd);
    exit(code);
}

/*
 * Prépare l'adresse du serveur cible : IPv4, port BEUIP_PORT, IP locale.
 */
static void set_local_target(struct sockaddr_in *target)
{
    clear_socket_addr(target);
    target->sin_family = AF_INET;
    target->sin_port = htons(BEUIP_PORT);
    target->sin_addr.s_addr = inet_addr(LOCAL_IP);
}

/*
 * Construit un message simple de la forme :
 *   [code][BEUIP][texte\0]
 *
 * Exemple : commande LIST ou ALL ou QUIT.
 * Retourne la taille du message construit, ou -1 si trop grand.
 */
static int build_simple_message(char *buffer, char code, const char *text)
{
    int size;

    size = 6 + text_length(text) + 1;
    if (size > BUFFER_SIZE)
        return -1;

    buffer[0] = code;                      /* 1 octet : code de commande */
    memcpy(buffer + 1, BEUIP_TAG, 5);      /* 5 octets : tag BEUIP      */
    memcpy(buffer + 6, text, (size_t)(size - 6));
    return size;
}

/*
 * Construit un message double de la forme :
 *   [code][BEUIP][chaine1\0][chaine2\0]
 *
 * Utilisé pour la commande privée : pseudo + message.
 */
static int build_double_message(char *buffer, char code,
                                const char *left, const char *right)
{
    int size;

    size = 6 + text_length(left) + 1 + text_length(right) + 1;
    if (size > BUFFER_SIZE)
        return -1;

    buffer[0] = code;
    memcpy(buffer + 1, BEUIP_TAG, 5);
    memcpy(buffer + 6, left, strlen(left) + 1U);
    memcpy(buffer + 7 + strlen(left), right, strlen(right) + 1U);
    return size;
}

/*
 * Affiche l'utilisation correcte du programme.
 */
static void print_usage(const char *program)
{
    fprintf(stderr, "usage :\n");
    fprintf(stderr, "  %s 3\n", program);
    fprintf(stderr, "  %s 4 pseudo message\n", program);
    fprintf(stderr, "  %s 5 message\n", program);
    fprintf(stderr, "  %s 0 pseudo\n", program);
}

/*
 * Vérifie une condition liée aux arguments.
 * Si la condition est fausse, on affiche l'aide puis on quitte.
 */
static void require_count(int ok, const char *program)
{
    if (ok)
        return;
    print_usage(program);
    exit(1);
}

/*
 * Prépare la commande LIST : pas de texte utile, seulement un message vide.
 */
static int prepare_list_command(int argc, char **argv, char *buffer)
{
    require_count(argc == 2, argv[0]);
    return build_simple_message(buffer, CODE_LIST, "");
}

/*
 * Prépare la commande PRIVATE : il faut un pseudo cible et un message.
 */
static int prepare_private_command(int argc, char **argv, char *buffer)
{
    require_count(argc == 4, argv[0]);
    return build_double_message(buffer, CODE_PRIVATE, argv[2], argv[3]);
}

/*
 * Prépare la commande ALL : il faut seulement un message.
 */
static int prepare_all_command(int argc, char **argv, char *buffer)
{
    require_count(argc == 3, argv[0]);
    return build_simple_message(buffer, CODE_ALL, argv[2]);
}

/*
 * Prépare la commande QUIT : on envoie le pseudo local.
 */
static int prepare_quit_command(int argc, char **argv, char *buffer)
{
    require_count(argc == 3, argv[0]);
    return build_simple_message(buffer, CODE_QUIT, argv[2]);
}

/*
 * Choisit la bonne préparation selon argv[1].
 */
static int prepare_command(int argc, char **argv, char *buffer)
{
    if (!strcmp(argv[1], "3"))
        return prepare_list_command(argc, argv, buffer);
    if (!strcmp(argv[1], "4"))
        return prepare_private_command(argc, argv, buffer);
    if (!strcmp(argv[1], "5"))
        return prepare_all_command(argc, argv, buffer);
    if (!strcmp(argv[1], "0"))
        return prepare_quit_command(argc, argv, buffer);

    print_usage(argv[0]);
    exit(2);
}

/*
 * Crée une socket UDP.
 */
static int create_udp_socket(void)
{
    int socket_fd;

    socket_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_fd == -1) {
        perror("socket");
        exit(3);
    }
    return socket_fd;
}

/*
 * Envoie le tampon buffer de taille size à la cible target.
 */
static void send_command(int socket_fd, const struct sockaddr_in *target,
                         const char *buffer, int size)
{
    if (sendto(socket_fd, buffer, (size_t)size, 0,
               (const struct sockaddr *)target, sizeof(*target)) == -1)
        fail_send(socket_fd, "sendto", 4);
}

/*
 * Programme principal :
 * 1) vérifie les arguments
 * 2) construit le message BEUIP
 * 3) crée la socket UDP
 * 4) envoie la commande au serveur local
 * 5) ferme la socket
 */
int main(int argc, char **argv)
{
    int socket_fd;
    int size;
    char buffer[BUFFER_SIZE + 1];
    struct sockaddr_in target;

    require_count(argc >= 2, argv[0]);
    size = prepare_command(argc, argv, buffer);
    require_count(size != -1, argv[0]);

    socket_fd = create_udp_socket();
    set_local_target(&target);
    send_command(socket_fd, &target, buffer, size);

    close(socket_fd);
    return 0;
}

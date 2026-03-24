#define _GNU_SOURCE
#include "creme.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define BEUIP_PORT 9998
#define BEUIP_TAG "BEUIP"
#define BUFFER_SIZE 1024
#define MAX_PEERS 255
#define LOOPBACK_IP "127.0.0.1"
#define BROADCAST_IP "255.255.255.255"

#ifdef TRACE
#define CTRACE(...) fprintf(stderr, __VA_ARGS__)
#else
#define CTRACE(...) do {} while (0)
#endif

enum beuip_code {
    CODE_QUIT = '0',
    CODE_HELLO = '1',
    CODE_ACK = '2',
    CODE_LIST = '3',
    CODE_PRIVATE = '4',
    CODE_ALL = '5',
    CODE_TEXT = '9'
};

struct peer_entry {
    char ip[16];
    char pseudo[256];
};

static struct peer_entry g_peer_table[MAX_PEERS];
static int g_peer_count = 0;
static int g_server_socket_fd = -1;
static volatile sig_atomic_t g_stop_requested = 0;
static char g_local_pseudo[256];

static void clear_addr(struct sockaddr_in *addr)
{
    memset(addr, 0, sizeof(*addr));
}

static void clear_buffer(char *buffer, size_t size)
{
    memset(buffer, 0, size);
}

static void copy_string(char *dst, size_t size, const char *src)
{
    if (!src)
        src = "";
    snprintf(dst, size, "%s", src);
}

static int text_length(const char *text)
{
    return (int)strlen(text);
}

static int enough_room(int size)
{
    return size <= BUFFER_SIZE;
}

static void fail_and_exit(const char *msg, int code)
{
    perror(msg);
    exit(code);
}

static char *ip_to_string(uint32_t host_ip)
{
    static char buffer[16];

    snprintf(buffer, sizeof(buffer), "%u.%u.%u.%u",
             (unsigned int)((host_ip >> 24) & 255U),
             (unsigned int)((host_ip >> 16) & 255U),
             (unsigned int)((host_ip >> 8) & 255U),
             (unsigned int)(host_ip & 255U));
    return buffer;
}

static int build_simple_message(char *buffer, char code, const char *text)
{
    int size = 6 + text_length(text) + 1;

    if (!enough_room(size))
        return -1;
    buffer[0] = code;
    memcpy(buffer + 1, BEUIP_TAG, 5);
    memcpy(buffer + 6, text, (size_t)(size - 6));
    return size;
}

static int build_double_message(char *buffer, char code,
                                const char *left, const char *right)
{
    int size = 6 + text_length(left) + 1 + text_length(right) + 1;

    if (!enough_room(size))
        return -1;
    buffer[0] = code;
    memcpy(buffer + 1, BEUIP_TAG, 5);
    memcpy(buffer + 6, left, strlen(left) + 1U);
    memcpy(buffer + 7 + strlen(left), right, strlen(right) + 1U);
    return size;
}

static void set_target(struct sockaddr_in *target, const char *ip)
{
    clear_addr(target);
    target->sin_family = AF_INET;
    target->sin_port = htons(BEUIP_PORT);
    target->sin_addr.s_addr = inet_addr(ip);
}

static int create_udp_socket(void)
{
    int socket_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    if (socket_fd == -1)
        fail_and_exit("socket", 2);
    return socket_fd;
}

static void enable_broadcast(int socket_fd)
{
    int yes = 1;

    if (setsockopt(socket_fd, SOL_SOCKET, SO_BROADCAST,
                   &yes, sizeof(yes)) == -1)
        fail_and_exit("setsockopt", 3);
}

static void bind_server_socket(int socket_fd)
{
    struct sockaddr_in server_addr;

    set_target(&server_addr, "0.0.0.0");
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(socket_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) == -1)
        fail_and_exit("bind", 4);
}

static int is_valid_code(char code)
{
    return code == CODE_QUIT || code == CODE_HELLO || code == CODE_ACK ||
           code == CODE_LIST || code == CODE_PRIVATE || code == CODE_ALL ||
           code == CODE_TEXT;
}

static int valid_header(const char *buffer, int size)
{
    if (size < 6)
        return 0;
    if (!is_valid_code(buffer[0]))
        return 0;
    return memcmp(buffer + 1, BEUIP_TAG, 5) == 0;
}

static const char *payload_text(const char *buffer)
{
    return buffer + 6;
}

static const char *second_payload_text(const char *buffer)
{
    return payload_text(buffer) + strlen(payload_text(buffer)) + 1U;
}

static int is_local_request(const struct sockaddr_in *sender)
{
    return ntohl(sender->sin_addr.s_addr) == 0x7F000001UL;
}

static int peer_index_by_pair(const char *ip, const char *pseudo)
{
    int index;

    for (index = 0; index < g_peer_count; index++)
        if (!strcmp(g_peer_table[index].ip, ip) &&
            !strcmp(g_peer_table[index].pseudo, pseudo))
            return index;
    return -1;
}

static int peer_index_by_ip(const char *ip)
{
    int index;

    for (index = 0; index < g_peer_count; index++)
        if (!strcmp(g_peer_table[index].ip, ip))
            return index;
    return -1;
}

static int peer_index_by_pseudo(const char *pseudo)
{
    int index;

    for (index = 0; index < g_peer_count; index++)
        if (!strcmp(g_peer_table[index].pseudo, pseudo))
            return index;
    return -1;
}

static void add_peer(const char *ip, const char *pseudo)
{
    if (g_peer_count >= MAX_PEERS)
        return;
    if (peer_index_by_pair(ip, pseudo) != -1)
        return;
    copy_string(g_peer_table[g_peer_count].ip,
                sizeof(g_peer_table[g_peer_count].ip), ip);
    copy_string(g_peer_table[g_peer_count].pseudo,
                sizeof(g_peer_table[g_peer_count].pseudo), pseudo);
    g_peer_count++;
}

static void remove_peer(const char *ip, const char *pseudo)
{
    int index = peer_index_by_pair(ip, pseudo);

    if (index == -1)
        return;
    while (index + 1 < g_peer_count) {
        g_peer_table[index] = g_peer_table[index + 1];
        index++;
    }
    g_peer_count--;
}

static void print_table(void)
{
    int index;

    printf("----- presents (%d) -----\n", g_peer_count);
    for (index = 0; index < g_peer_count; index++)
        printf("%3d : %-15s %s\n", index + 1,
               g_peer_table[index].ip, g_peer_table[index].pseudo);
    printf("-------------------------\n");
}

static void send_buffer_to(int socket_fd, const struct sockaddr_in *target,
                           const char *buffer, int size)
{
    if (sendto(socket_fd, buffer, (size_t)size, 0,
               (const struct sockaddr *)target, sizeof(*target)) == -1)
        perror("sendto");
}

static void send_simple_to_ip(int socket_fd, const char *ip,
                              char code, const char *text)
{
    struct sockaddr_in target;
    char buffer[BUFFER_SIZE + 1];
    int size = build_simple_message(buffer, code, text);

    if (size == -1)
        return;
    set_target(&target, ip);
    send_buffer_to(socket_fd, &target, buffer, size);
}

static void send_ack_to_sender(int socket_fd, const struct sockaddr_in *sender)
{
    char buffer[BUFFER_SIZE + 1];
    int size = build_simple_message(buffer, CODE_ACK, g_local_pseudo);

    if (size == -1)
        return;
    send_buffer_to(socket_fd, sender, buffer, size);
}

static void send_presence_broadcast(int socket_fd, char code)
{
    send_simple_to_ip(socket_fd, BROADCAST_IP, code, g_local_pseudo);
}

static void trace_presence(const char *label, const char *pseudo, const char *ip)
{
    CTRACE("[TRACE creme] %s : %s (%s)\n", label, pseudo, ip);
    (void)label;
    (void)pseudo;
    (void)ip;
}

static void store_remote_pseudo(const char *ip, const char *pseudo)
{
    if (strcmp(pseudo, g_local_pseudo) != 0)
        add_peer(ip, pseudo);
}

static void handle_quit_message(const char *ip, const char *pseudo)
{
    remove_peer(ip, pseudo);
    trace_presence("depart", pseudo, ip);
}

static void handle_hello_message(int socket_fd, const struct sockaddr_in *sender,
                                 const char *ip, const char *pseudo)
{
    store_remote_pseudo(ip, pseudo);
    trace_presence("presence", pseudo, ip);
    send_ack_to_sender(socket_fd, sender);
}

static void handle_ack_message(const char *ip, const char *pseudo)
{
    store_remote_pseudo(ip, pseudo);
    trace_presence("accuse", pseudo, ip);
}

static void print_unknown_pseudo(const char *pseudo)
{
    printf("Pseudo inconnu : %s\n", pseudo);
}

static void forward_private_message(int socket_fd, const char *pseudo, const char *text)
{
    int index = peer_index_by_pseudo(pseudo);

    if (index == -1) {
        print_unknown_pseudo(pseudo);
        return;
    }
    send_simple_to_ip(socket_fd, g_peer_table[index].ip, CODE_TEXT, text);
}

static void forward_all_message(int socket_fd, const char *text)
{
    int index;

    for (index = 0; index < g_peer_count; index++)
        if (strcmp(g_peer_table[index].pseudo, g_local_pseudo) != 0)
            send_simple_to_ip(socket_fd, g_peer_table[index].ip, CODE_TEXT, text);
}

static void print_text_message(const char *ip, const char *text)
{
    int index = peer_index_by_ip(ip);

    if (index == -1)
        printf("Message recu d'une IP inconnue (%s) : %s\n", ip, text);
    else
        printf("Message de %s : %s\n", g_peer_table[index].pseudo, text);
}

static int local_command_allowed(const struct sockaddr_in *sender)
{
    if (is_local_request(sender))
        return 1;
    printf("Commande refusee : source non locale\n");
    return 0;
}

static void handle_local_command(int socket_fd, const struct sockaddr_in *sender,
                                 const char *buffer)
{
    if (!local_command_allowed(sender))
        return;
    if (buffer[0] == CODE_LIST)
        print_table();
    else if (buffer[0] == CODE_PRIVATE)
        forward_private_message(socket_fd, payload_text(buffer), second_payload_text(buffer));
    else if (buffer[0] == CODE_ALL)
        forward_all_message(socket_fd, payload_text(buffer));
}

static void handle_remote_message(int socket_fd, const struct sockaddr_in *sender,
                                  const char *ip, const char *buffer)
{
    if (buffer[0] == CODE_QUIT)
        handle_quit_message(ip, payload_text(buffer));
    else if (buffer[0] == CODE_HELLO)
        handle_hello_message(socket_fd, sender, ip, payload_text(buffer));
    else if (buffer[0] == CODE_ACK)
        handle_ack_message(ip, payload_text(buffer));
    else if (buffer[0] == CODE_TEXT)
        print_text_message(ip, payload_text(buffer));
}

static void dispatch_message(int socket_fd, const struct sockaddr_in *sender,
                             const char *buffer, const char *ip)
{
    if (buffer[0] == CODE_LIST || buffer[0] == CODE_PRIVATE || buffer[0] == CODE_ALL)
        handle_local_command(socket_fd, sender, buffer);
    else
        handle_remote_message(socket_fd, sender, ip, buffer);
}

static void on_server_stop_signal(int signal_number)
{
    (void)signal_number;
    g_stop_requested = 1;
}

static void install_server_signals(void)
{
    struct sigaction action;

    memset(&action, 0, sizeof(action));
    action.sa_handler = on_server_stop_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGUSR1, &action, NULL);
    signal(SIGINT, SIG_IGN);
}

static void init_server_state(const char *pseudo)
{
    g_peer_count = 0;
    g_stop_requested = 0;
    copy_string(g_local_pseudo, sizeof(g_local_pseudo), pseudo);
    add_peer(LOOPBACK_IP, g_local_pseudo);
}

static void print_start_message(void)
{
    printf("Serveur BEUIP sur le port %d\n", BEUIP_PORT);
    printf("Pseudo local : %s\n", g_local_pseudo);
    fflush(stdout);
}

static int receive_message(struct sockaddr_in *sender, char *buffer)
{
    socklen_t sender_size = (socklen_t)sizeof(*sender);
    int size = (int)recvfrom(g_server_socket_fd, buffer, BUFFER_SIZE, 0,
                             (struct sockaddr *)sender, &sender_size);

    if (size == -1 && errno != EINTR)
        perror("recvfrom");
    return size;
}

static void process_one_message(void)
{
    struct sockaddr_in sender;
    char buffer[BUFFER_SIZE + 1];
    int size;

    clear_buffer(buffer, sizeof(buffer));
    size = receive_message(&sender, buffer);
    if (size <= 0 || !valid_header(buffer, size))
        return;
    dispatch_message(g_server_socket_fd, &sender, buffer,
                     ip_to_string(ntohl(sender.sin_addr.s_addr)));
}

static void open_server_socket(void)
{
    g_server_socket_fd = create_udp_socket();
    enable_broadcast(g_server_socket_fd);
    bind_server_socket(g_server_socket_fd);
}

static void run_server_loop(void)
{
    while (!g_stop_requested)
        process_one_message();
}

static void close_server_socket(void)
{
    if (g_server_socket_fd != -1)
        close(g_server_socket_fd);
    g_server_socket_fd = -1;
}

static int creme_server_run(const char *pseudo)
{
    init_server_state(pseudo);
    open_server_socket();
    install_server_signals();
    print_start_message();
    send_presence_broadcast(g_server_socket_fd, CODE_HELLO);
    run_server_loop();
    send_presence_broadcast(g_server_socket_fd, CODE_QUIT);
    close_server_socket();
    return 0;
}

static int send_local_simple(char code, const char *text)
{
    int socket_fd;
    struct sockaddr_in target;
    char buffer[BUFFER_SIZE + 1];
    int size = build_simple_message(buffer, code, text);

    if (size == -1) {
        fprintf(stderr, "creme: message trop long\n");
        return -1;
    }
    socket_fd = create_udp_socket();
    set_target(&target, LOOPBACK_IP);
    send_buffer_to(socket_fd, &target, buffer, size);
    close(socket_fd);
    return 0;
}

static int send_local_double(char code, const char *left, const char *right)
{
    int socket_fd;
    struct sockaddr_in target;
    char buffer[BUFFER_SIZE + 1];
    int size = build_double_message(buffer, code, left, right);

    if (size == -1) {
        fprintf(stderr, "creme: message trop long\n");
        return -1;
    }
    socket_fd = create_udp_socket();
    set_target(&target, LOOPBACK_IP);
    send_buffer_to(socket_fd, &target, buffer, size);
    close(socket_fd);
    return 0;
}

static int start_pseudo_missing(const char *pseudo)
{
    if (pseudo && pseudo[0] != '\0')
        return 0;
    fprintf(stderr, "beuip start: pseudo manquant\n");
    return 1;
}

static pid_t fork_beuip_server(const char *pseudo)
{
    pid_t pid = fork();

    if (pid < 0) {
        perror("fork");
        return -1;
    }
    if (pid == 0) {
        creme_server_run(pseudo);
        _exit(0);
    }
    return pid;
}

int creme_beuip_start(const char *pseudo, pid_t *pid_out)
{
    pid_t pid;

    if (start_pseudo_missing(pseudo))
        return -1;
    pid = fork_beuip_server(pseudo);
    if (pid < 0)
        return -1;
    if (pid_out)
        *pid_out = pid;
    return 0;
}

static int invalid_server_pid(pid_t pid)
{
    if (pid > 0)
        return 0;
    fprintf(stderr, "beuip stop: aucun serveur actif\n");
    return 1;
}

static int send_stop_signal(pid_t pid)
{
    if (kill(pid, SIGUSR1) == -1) {
        perror("kill");
        return -1;
    }
    return 0;
}

static int wait_server_termination(pid_t pid)
{
    int status;

    if (waitpid(pid, &status, 0) == -1) {
        perror("waitpid");
        return -1;
    }
    return 0;
}

int creme_beuip_stop(pid_t pid)
{
    if (invalid_server_pid(pid))
        return -1;
    if (send_stop_signal(pid) != 0)
        return -1;
    return wait_server_termination(pid);
}

int creme_mess_list(void)
{
    return send_local_simple(CODE_LIST, "");
}

int creme_mess_to(const char *pseudo, const char *message)
{
    if (!pseudo || pseudo[0] == '\0' || !message || message[0] == '\0') {
        fprintf(stderr, "mess to: pseudo ou message manquant\n");
        return -1;
    }
    return send_local_double(CODE_PRIVATE, pseudo, message);
}

int creme_mess_all(const char *message)
{
    if (!message || message[0] == '\0') {
        fprintf(stderr, "mess all: message manquant\n");
        return -1;
    }
    return send_local_simple(CODE_ALL, message);
}

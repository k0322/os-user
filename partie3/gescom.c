#define _GNU_SOURCE
#include "gescom.h"
#include "creme.h"

#include <errno.h>
#include <fcntl.h>
#include <readline/readline.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define BICEPS_VERSION "2.0"
#define MESS_BUFFER_SIZE 1024

#ifdef TRACE
#define TPRINTF(...) fprintf(stderr, __VA_ARGS__)
#else
#define TPRINTF(...) do {} while (0)
#endif

static char **g_words = NULL;
static int g_word_count = 0;
static pid_t g_beuip_pid = -1;
static char g_beuip_pseudo[256] = "";

static int has_pipe(const char *text);
static int only_spaces(const char *text);
static char *trim_left(char *text);
static char **parse_argv(char *cmd, int *argc_out);
static void free_argv(char **argv);
static void remove_args(char **argv, int index, int count);
static int heredoc_to_stdin(const char *delimiter);
static int apply_redirections(char ***argvp);
static int exec_pipeline(char *line);
static void join_words(char *dst, size_t size, int start, int count, char **argv);
static int beuip_running(void);

static void fail_and_exit(const char *message)
{
    perror(message);
    exit(1);
}

static void *xrealloc(void *ptr, size_t size)
{
    void *new_ptr = realloc(ptr, size);
    if (!new_ptr)
        fail_and_exit("realloc");
    return new_ptr;
}

static char *xstrdup(const char *text)
{
    char *copy = strdup(text);
    if (!copy)
        fail_and_exit("strdup");
    return copy;
}

void freeMots(void)
{
    int index;

    if (!g_words)
        return;
    for (index = 0; index < g_word_count; index++)
        free(g_words[index]);
    free(g_words);
    g_words = NULL;
    g_word_count = 0;
}

static void append_word(const char *token)
{
    g_words = xrealloc(g_words, (size_t)(g_word_count + 2) * sizeof(char *));
    g_words[g_word_count] = xstrdup(token);
    g_word_count++;
    g_words[g_word_count] = NULL;
}

int analyseCom(char *buffer)
{
    char *token;

    freeMots();
    if (!buffer)
        return 0;
    while ((token = strsep(&buffer, " \t\n")) != NULL)
        if (token[0] != '\0')
            append_word(token);
    return g_word_count;
}

#define NBMAXC 32
typedef int (*internal_command)(int, char **);
typedef struct { const char *name; internal_command function; } ComInt;

static ComInt g_internal_commands[NBMAXC];
static int g_internal_count = 0;

static void add_internal_command(const char *name, internal_command function)
{
    if (g_internal_count >= NBMAXC) {
        fprintf(stderr, "Erreur: trop de commandes internes (NBMAXC=%d)\n", NBMAXC);
        exit(1);
    }
    g_internal_commands[g_internal_count].name = name;
    g_internal_commands[g_internal_count].function = function;
    g_internal_count++;
}

void listeComInt(void)
{
    int index;

    printf("Commandes internes:\n");
    for (index = 0; index < g_internal_count; index++)
        printf("  %s\n", g_internal_commands[index].name);
}

static int command_exit(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    finComInt();
    exit(0);
}

static int command_help(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    listeComInt();
    printf("\n");
    printf("beuip start pseudo   : lance le serveur BEUIP dans un fils\n");
    printf("beuip stop           : arrete proprement le serveur BEUIP\n");
    printf("mess list            : affiche les pseudos presents\n");
    printf("mess to pseudo msg   : envoie un message prive\n");
    printf("mess all msg         : envoie un message a tout le monde\n");
    return 0;
}

static int command_version(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("biceps version %s (gescom %s, creme %s)\n",
           BICEPS_VERSION, GESCOM_VERSION, CREME_VERSION);
    return 0;
}

static int command_pwd(int argc, char **argv)
{
    char current_dir[4096];

    (void)argc;
    (void)argv;
    if (!getcwd(current_dir, sizeof(current_dir))) {
        perror("getcwd");
        return 1;
    }
    printf("%s\n", current_dir);
    return 0;
}

static const char *cd_target_path(int argc, char **argv)
{
    const char *path = (argc < 2) ? getenv("HOME") : argv[1];
    return path ? path : "/";
}

static int command_cd(int argc, char **argv)
{
    const char *path = cd_target_path(argc, argv);

    if (chdir(path) != 0) {
        fprintf(stderr, "cd: %s: %s\n", path, strerror(errno));
        return 1;
    }
    return 0;
}

static void reset_beuip_state(void)
{
    g_beuip_pid = -1;
    g_beuip_pseudo[0] = '\0';
}

static int beuip_running(void)
{
    if (g_beuip_pid <= 0)
        return 0;
    if (kill(g_beuip_pid, 0) == -1 && errno == ESRCH) {
        reset_beuip_state();
        return 0;
    }
    return 1;
}

static int start_beuip_server(char **argv)
{
    if (creme_beuip_start(argv[2], &g_beuip_pid) != 0)
        return 1;
    snprintf(g_beuip_pseudo, sizeof(g_beuip_pseudo), "%s", argv[2]);
    printf("Serveur BEUIP lance (pid=%ld, pseudo=%s)\n",
           (long)g_beuip_pid, g_beuip_pseudo);
    return 0;
}

static int stop_beuip_server(void)
{
    if (creme_beuip_stop(g_beuip_pid) != 0)
        return 1;
    printf("Serveur BEUIP arrete (%s)\n", g_beuip_pseudo);
    reset_beuip_state();
    return 0;
}

static int handle_beuip_start(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: beuip start pseudo\n");
        return 1;
    }
    if (beuip_running()) {
        fprintf(stderr, "beuip: serveur deja actif (pid=%ld, pseudo=%s)\n",
                (long)g_beuip_pid, g_beuip_pseudo);
        return 1;
    }
    return start_beuip_server(argv);
}

static int handle_beuip_stop(int argc)
{
    if (argc != 2) {
        fprintf(stderr, "usage: beuip stop\n");
        return 1;
    }
    if (!beuip_running()) {
        fprintf(stderr, "beuip: aucun serveur actif\n");
        return 1;
    }
    return stop_beuip_server();
}

static int command_beuip(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: beuip start pseudo | beuip stop\n");
        return 1;
    }
    if (strcmp(argv[1], "start") == 0)
        return handle_beuip_start(argc, argv);
    if (strcmp(argv[1], "stop") == 0)
        return handle_beuip_stop(argc);
    fprintf(stderr, "usage: beuip start pseudo | beuip stop\n");
    return 1;
}

static void append_word_separator(char *dst, size_t size, size_t *used)
{
    if (*used > 0 && *used + 1 < size) {
        dst[*used] = ' ';
        (*used)++;
        dst[*used] = '\0';
    }
}

static int append_word_text(char *dst, size_t size, size_t *used, const char *text)
{
    int written = snprintf(dst + *used, size - *used, "%s", text);

    if (written < 0)
        return -1;
    if ((size_t)written >= size - *used) {
        dst[size - 1] = '\0';
        return -1;
    }
    *used += (size_t)written;
    return 0;
}

static void join_words(char *dst, size_t size, int start, int count, char **argv)
{
    int index;
    size_t used = 0;

    if (size == 0)
        return;
    dst[0] = '\0';
    for (index = start; index < count; index++) {
        append_word_separator(dst, size, &used);
        if (append_word_text(dst, size, &used, argv[index]) != 0)
            return;
    }
}

static int message_server_required(void)
{
    if (beuip_running())
        return 1;
    fprintf(stderr, "mess: le serveur BEUIP n'est pas lance\n");
    return 0;
}

static int message_usage_error(void)
{
    fprintf(stderr, "usage: mess list | mess to pseudo message | mess all message\n");
    return 1;
}

static int handle_mess_list(int argc)
{
    if (argc != 2) {
        fprintf(stderr, "usage: mess list\n");
        return 1;
    }
    return (creme_mess_list() == 0) ? 0 : 1;
}

static int handle_mess_to(int argc, char **argv)
{
    char message[MESS_BUFFER_SIZE];

    if (argc < 4) {
        fprintf(stderr, "usage: mess to pseudo message\n");
        return 1;
    }
    join_words(message, sizeof(message), 3, argc, argv);
    return (creme_mess_to(argv[2], message) == 0) ? 0 : 1;
}

static int handle_mess_all(int argc, char **argv)
{
    char message[MESS_BUFFER_SIZE];

    if (argc < 3) {
        fprintf(stderr, "usage: mess all message\n");
        return 1;
    }
    join_words(message, sizeof(message), 2, argc, argv);
    return (creme_mess_all(message) == 0) ? 0 : 1;
}

static int command_mess(int argc, char **argv)
{
    if (!message_server_required())
        return 1;
    if (argc < 2)
        return message_usage_error();
    if (strcmp(argv[1], "list") == 0)
        return handle_mess_list(argc);
    if (strcmp(argv[1], "to") == 0)
        return handle_mess_to(argc, argv);
    if (strcmp(argv[1], "all") == 0)
        return handle_mess_all(argc, argv);
    return message_usage_error();
}

void majComInt(void)
{
    g_internal_count = 0;
    add_internal_command("exit", command_exit);
    add_internal_command("help", command_help);
    add_internal_command("vers", command_version);
    add_internal_command("pwd", command_pwd);
    add_internal_command("cd", command_cd);
    add_internal_command("beuip", command_beuip);
    add_internal_command("mess", command_mess);
}

void finComInt(void)
{
    if (beuip_running()) {
        TPRINTF("[TRACE] arret automatique du serveur BEUIP\n");
        creme_beuip_stop(g_beuip_pid);
        reset_beuip_state();
    }
    freeMots();
}

int execComInt(int argc, char **argv)
{
    int index;

    if (argc <= 0 || !argv || !argv[0])
        return 0;
    for (index = 0; index < g_internal_count; index++)
        if (strcmp(argv[0], g_internal_commands[index].name) == 0) {
            TPRINTF("[TRACE] interne: %s\n", argv[0]);
            g_internal_commands[index].function(argc, argv);
            return 1;
        }
    return 0;
}

static void remove_args(char **argv, int index, int count)
{
    int cursor = index;

    while (argv[cursor + count]) {
        argv[cursor] = argv[cursor + count];
        cursor++;
    }
    argv[cursor] = NULL;
}

static int write_heredoc_content(int write_fd, const char *delimiter)
{
    while (1) {
        char *line = readline("heredoc> ");
        if (!line)
            return 0;
        if (strcmp(line, delimiter) == 0) {
            free(line);
            return 0;
        }
        write(write_fd, line, strlen(line));
        write(write_fd, "\n", 1);
        free(line);
    }
}

static int connect_fd_to_stdin(int read_fd)
{
    if (dup2(read_fd, STDIN_FILENO) < 0) {
        perror("dup2");
        close(read_fd);
        return -1;
    }
    close(read_fd);
    return 0;
}

static int heredoc_to_stdin(const char *delimiter)
{
    int pipe_fd[2];

    if (pipe(pipe_fd) < 0) {
        perror("pipe");
        return -1;
    }
    if (write_heredoc_content(pipe_fd[1], delimiter) < 0) {
        close(pipe_fd[0]);
        close(pipe_fd[1]);
        return -1;
    }
    close(pipe_fd[1]);
    return connect_fd_to_stdin(pipe_fd[0]);
}

static int open_and_dup(const char *path, int flags, mode_t mode, int target_fd)
{
    int fd = open(path, flags, mode);

    if (fd < 0) {
        fprintf(stderr, "%s: %s\n", path, strerror(errno));
        return -1;
    }
    if (dup2(fd, target_fd) < 0) {
        perror("dup2");
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static int require_redirection_target(char **argv, int index, const char *token)
{
    if (argv[index + 1])
        return 0;
    fprintf(stderr, "biceps: syntax error near '%s'\n", token);
    return -1;
}

static int apply_input_redirect(char **argv, int index)
{
    if (require_redirection_target(argv, index, "<") < 0)
        return -1;
    if (open_and_dup(argv[index + 1], O_RDONLY, 0, STDIN_FILENO) < 0)
        return -1;
    remove_args(argv, index, 2);
    return 1;
}

static int apply_output_redirect(char **argv, int index)
{
    if (require_redirection_target(argv, index, ">") < 0)
        return -1;
    if (open_and_dup(argv[index + 1], O_WRONLY | O_CREAT | O_TRUNC, 0644,
                     STDOUT_FILENO) < 0)
        return -1;
    remove_args(argv, index, 2);
    return 1;
}

static int apply_append_redirect(char **argv, int index)
{
    if (require_redirection_target(argv, index, ">>") < 0)
        return -1;
    if (open_and_dup(argv[index + 1], O_WRONLY | O_CREAT | O_APPEND, 0644,
                     STDOUT_FILENO) < 0)
        return -1;
    remove_args(argv, index, 2);
    return 1;
}

static int apply_stderr_redirect(char **argv, int index)
{
    if (require_redirection_target(argv, index, "2>") < 0)
        return -1;
    if (open_and_dup(argv[index + 1], O_WRONLY | O_CREAT | O_TRUNC, 0644,
                     STDERR_FILENO) < 0)
        return -1;
    remove_args(argv, index, 2);
    return 1;
}

static int apply_stderr_append_redirect(char **argv, int index)
{
    if (require_redirection_target(argv, index, "2>>") < 0)
        return -1;
    if (open_and_dup(argv[index + 1], O_WRONLY | O_CREAT | O_APPEND, 0644,
                     STDERR_FILENO) < 0)
        return -1;
    remove_args(argv, index, 2);
    return 1;
}

static int apply_heredoc_redirect(char **argv, int index)
{
    if (require_redirection_target(argv, index, "<<") < 0)
        return -1;
    if (heredoc_to_stdin(argv[index + 1]) < 0)
        return -1;
    remove_args(argv, index, 2);
    return 1;
}

static int try_apply_redirection(char **argv, int index)
{
    if (strcmp(argv[index], "<") == 0)
        return apply_input_redirect(argv, index);
    if (strcmp(argv[index], ">") == 0)
        return apply_output_redirect(argv, index);
    if (strcmp(argv[index], ">>") == 0)
        return apply_append_redirect(argv, index);
    if (strcmp(argv[index], "2>") == 0)
        return apply_stderr_redirect(argv, index);
    if (strcmp(argv[index], "2>>") == 0)
        return apply_stderr_append_redirect(argv, index);
    if (strcmp(argv[index], "<<") == 0)
        return apply_heredoc_redirect(argv, index);
    return 0;
}

static int apply_redirections(char ***argvp)
{
    char **argv = *argvp;
    int index = 0;

    if (!argv)
        return 0;
    while (argv[index]) {
        int result = try_apply_redirection(argv, index);
        if (result < 0)
            return -1;
        if (result == 0)
            index++;
    }
    *argvp = argv;
    return 0;
}

static int wait_child_process(pid_t pid)
{
    int status;

    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        return -1;
    }
    return 0;
}

static void run_external_child(char **argv)
{
    if (apply_redirections(&argv) < 0)
        _exit(2);
    TPRINTF("[TRACE] execvp: %s\n", argv[0]);
    execvp(argv[0], argv);
    fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
    _exit(127);
}

int execComExt(char **argv)
{
    pid_t pid;

    if (!argv || !argv[0])
        return 0;
    pid = fork();
    if (pid < 0) {
        perror("fork");
        return -1;
    }
    if (pid == 0)
        run_external_child(argv);
    return wait_child_process(pid);
}

static int has_pipe(const char *text)
{
    while (text && *text) {
        if (*text == '|')
            return 1;
        text++;
    }
    return 0;
}

static int only_spaces(const char *text)
{
    while (text && *text) {
        if (*text != ' ' && *text != '\t' && *text != '\n')
            return 0;
        text++;
    }
    return 1;
}

static char *trim_left(char *text)
{
    while (text && (*text == ' ' || *text == '\t' || *text == '\n'))
        text++;
    return text;
}

static char **parse_argv(char *cmd, int *argc_out)
{
    char **argv = NULL;
    int argc = 0;
    char *token;

    while ((token = strsep(&cmd, " \t\n")) != NULL) {
        if (token[0] == '\0')
            continue;
        argv = xrealloc(argv, (size_t)(argc + 2) * sizeof(char *));
        argv[argc++] = xstrdup(token);
        argv[argc] = NULL;
    }
    if (argc_out)
        *argc_out = argc;
    return argv;
}

static void free_argv(char **argv)
{
    int index;

    if (!argv)
        return;
    for (index = 0; argv[index]; index++)
        free(argv[index]);
    free(argv);
}

static char **collect_pipeline_segments(char *line, int *segment_count)
{
    char **segments = NULL;
    char *segment;

    *segment_count = 0;
    while ((segment = strsep(&line, "|")) != NULL) {
        segment = trim_left(segment);
        if (segment[0] == '\0' || only_spaces(segment))
            continue;
        segments = xrealloc(segments, (size_t)(*segment_count + 1) * sizeof(char *));
        segments[*segment_count] = segment;
        (*segment_count)++;
    }
    return segments;
}

static int create_pipeline_pipes(int *pipe_fds, int segment_count)
{
    int index;

    for (index = 0; index < segment_count - 1; index++)
        if (pipe(pipe_fds + 2 * index) < 0) {
            perror("pipe");
            return -1;
        }
    return 0;
}

static void close_pipeline_pipes(int *pipe_fds, int count)
{
    int index;

    for (index = 0; index < count; index++)
        close(pipe_fds[index]);
}

static void connect_pipeline_stdio(int *pipe_fds, int index, int segment_count)
{
    if (index > 0)
        dup2(pipe_fds[2 * (index - 1)], STDIN_FILENO);
    if (index < segment_count - 1)
        dup2(pipe_fds[2 * index + 1], STDOUT_FILENO);
    close_pipeline_pipes(pipe_fds, 2 * (segment_count - 1));
}

static void execute_pipeline_command(char *segment)
{
    int argc = 0;
    char **argv = parse_argv(segment, &argc);

    if (!argv || !argv[0])
        _exit(0);
    if (apply_redirections(&argv) < 0)
        _exit(2);
    if (execComInt(argc, argv)) {
        free_argv(argv);
        _exit(0);
    }
    TPRINTF("[TRACE] pipe execvp: %s\n", argv[0]);
    execvp(argv[0], argv);
    fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
    free_argv(argv);
    _exit(127);
}

static int spawn_pipeline_child(char *segment, int *pipe_fds,
                                int index, int segment_count)
{
    pid_t pid = fork();

    if (pid < 0) {
        perror("fork");
        return -1;
    }
    if (pid == 0) {
        connect_pipeline_stdio(pipe_fds, index, segment_count);
        execute_pipeline_command(segment);
    }
    return pid;
}

static int spawn_pipeline_children(pid_t *pids, char **segments,
                                   int *pipe_fds, int segment_count)
{
    int index;

    for (index = 0; index < segment_count; index++) {
        pids[index] = spawn_pipeline_child(segments[index], pipe_fds,
                                           index, segment_count);
        if (pids[index] < 0)
            return -1;
    }
    return 0;
}

static void wait_pipeline_children(pid_t *pids, int segment_count)
{
    int index;

    for (index = 0; index < segment_count; index++)
        waitpid(pids[index], NULL, 0);
}

static int prepare_pipeline(char *line, char ***segments_out, int *segment_count)
{
    *segments_out = collect_pipeline_segments(line, segment_count);
    if (*segment_count == 0) {
        free(*segments_out);
        return 0;
    }
    return 1;
}

static int exec_pipeline_with_segments(char **segments, int segment_count)
{
    pid_t *pids = xrealloc(NULL, (size_t)segment_count * sizeof(pid_t));
    int pipe_fds[2 * (segment_count > 0 ? segment_count - 1 : 1)];

    if (create_pipeline_pipes(pipe_fds, segment_count) < 0) {
        free(pids);
        return -1;
    }
    if (spawn_pipeline_children(pids, segments, pipe_fds, segment_count) < 0) {
        free(pids);
        return -1;
    }
    close_pipeline_pipes(pipe_fds, 2 * (segment_count - 1));
    wait_pipeline_children(pids, segment_count);
    free(pids);
    return 0;
}

static int exec_pipeline(char *line)
{
    char **segments;
    int segment_count = 0;
    int status = prepare_pipeline(line, &segments, &segment_count);

    if (status <= 0)
        return (status < 0) ? -1 : 0;
    status = exec_pipeline_with_segments(segments, segment_count);
    free(segments);
    return status;
}

static void execute_simple_command(char *command)
{
    analyseCom(command);
    if (g_word_count > 0)
        if (!execComInt(g_word_count, g_words))
            execComExt(g_words);
    freeMots();
}

void execLine(char *line)
{
    char *command;

    while ((command = strsep(&line, ";")) != NULL) {
        command = trim_left(command);
        if (!command || command[0] == '\0' || only_spaces(command))
            continue;
        if (has_pipe(command))
            exec_pipeline(command);
        else
            execute_simple_command(command);
    }
}

#define _GNU_SOURCE
#include <readline/history.h>
#include <readline/readline.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gescom.h"

static char *history_file_path = NULL;

static void exit_on_alloc_error(void *ptr)
{
    if (!ptr) {
        perror("malloc");
        exit(1);
    }
}

static char *build_histfile(void)
{
    const char *home = getenv("HOME");
    char *path;

    if (!home)
        home = ".";
    path = malloc(strlen(home) + strlen("/.biceps_history") + 1U);
    exit_on_alloc_error(path);
    sprintf(path, "%s/.biceps_history", home);
    return path;
}

static int only_spaces(const char *text)
{
    while (*text) {
        if (*text != ' ' && *text != '\t' && *text != '\n')
            return 0;
        text++;
    }
    return 1;
}

static int useful_line(const char *text)
{
    return text && text[0] != '\0' && !only_spaces(text);
}

static void on_sigint(int signal_number)
{
    (void)signal_number;
    rl_replace_line("", 0);
    write(STDOUT_FILENO, "\n", 1);
    rl_on_new_line();
    rl_redisplay();
}

static char prompt_end_char(void)
{
    return (geteuid() == 0) ? '#' : '$';
}

static void fill_host_name(char *host, size_t size)
{
    if (gethostname(host, size) != 0)
        snprintf(host, size, "%s", "unknownhost");
}

static char *build_prompt(void)
{
    const char *user = getenv("USER");
    char host[256];
    char *prompt;

    if (!user)
        user = "unknown";
    fill_host_name(host, sizeof(host));
    prompt = malloc(strlen(user) + strlen(host) + 4U);
    exit_on_alloc_error(prompt);
    sprintf(prompt, "%s@%s%c ", user, host, prompt_end_char());
    return prompt;
}

static void setup_history(void)
{
    history_file_path = build_histfile();
    using_history();
    read_history(history_file_path);
}

static void cleanup_shell(char *prompt)
{
    write_history(history_file_path);
    finComInt();
    free(history_file_path);
    free(prompt);
}

static void run_shell_loop(const char *prompt)
{
    while (1) {
        char *line = readline(prompt);
        if (!line)
            return;
        if (useful_line(line))
            add_history(line);
        execLine(line);
        free(line);
    }
}

int main(void)
{
    char *prompt;

    signal(SIGINT, on_sigint);
    majComInt();
    setup_history();
    prompt = build_prompt();
    run_shell_loop(prompt);
    cleanup_shell(prompt);
    printf("Sortie correcte de biceps (EOF / Ctrl-D). Bye !\n");
    return 0;
}

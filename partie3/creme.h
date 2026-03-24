#ifndef CREME_H
#define CREME_H

#include <sys/types.h>

/* Version indépendante de la librairie réseau */
#define CREME_VERSION "1.0"

/* Lance le serveur BEUIP dans un processus fils */
int creme_beuip_start(const char *pseudo, pid_t *pid_out);

/* Demande l'arrêt propre du serveur BEUIP */
int creme_beuip_stop(pid_t pid);

/* Commandes locales envoyées au serveur BEUIP */
int creme_mess_list(void);
int creme_mess_to(const char *pseudo, const char *message);
int creme_mess_all(const char *message);

#endif

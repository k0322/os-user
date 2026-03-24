#ifndef GESCOM_H
#define GESCOM_H

/* Version indépendante de la librairie */
#define GESCOM_VERSION "2.0"

/* Initialise le tableau des commandes internes */
void majComInt(void);

/* Libère les ressources internes avant de quitter */
void finComInt(void);

/* Liste les commandes internes */
void listeComInt(void);

/* Analyse une commande simple en mots (remplit un argv interne) */
int analyseCom(char *b);

/* Libère les mots de la dernière analyse */
void freeMots(void);

/* Exécute une commande interne si reconnue : 1 si exécutée, 0 sinon */
int execComInt(int N, char **P);

/* Exécute une commande externe (fork/execvp/waitpid) */
int execComExt(char **P);

/* Exécute une ligne complète :
   - sépare par ';' (séquentiel)
   - gère aussi les pipelines avec '|'
   - gère les redirections (<, >, >>, 2>, 2>>, <<) */
void execLine(char *line);

#endif

# BICEPS / BEUIP / CREME

## Description
Ce projet implémente un mini shell nommé **biceps**.  
Il permet d’exécuter des commandes internes et externes, avec gestion de `;`, des pipes `|`, et des redirections `<`, `>`, `>>`, `2>`, `2>>`, `<<`. Le shell utilise aussi une petite librairie réseau **creme** pour lancer un serveur **BEUIP** et envoyer des messages locaux ou réseau. :contentReference[oaicite:0]{index=0} :contentReference[oaicite:1]{index=1} :contentReference[oaicite:2]{index=2}

## Structure du code
- **biceps.c** : programme principal du shell.  
  Il gère l’invite de commande, l’historique `readline`, le signal `Ctrl+C`, puis appelle `execLine()` pour exécuter chaque ligne entrée par l’utilisateur. :contentReference[oaicite:3]{index=3}

- **gescom.c / gescom.h** : gestion des commandes.  
  Ce module contient :
  - l’analyse d’une commande en mots,
  - les commandes internes (`exit`, `help`, `vers`, `pwd`, `cd`, `beuip`, `mess`),
  - l’exécution des commandes externes,
  - les pipes,
  - les redirections,
  - le découpage d’une ligne complète. :contentReference[oaicite:4]{index=4} :contentReference[oaicite:5]{index=5}

- **creme.c / creme.h** : librairie réseau.  
  Ce module gère le protocole **BEUIP** : démarrage/arrêt du serveur, mémorisation des pseudos présents, envoi de messages privés ou globaux, et affichage des messages reçus. :contentReference[oaicite:6]{index=6} :contentReference[oaicite:7]{index=7}

- **servbeuip.c** : version serveur autonome de test du protocole BEUIP. :contentReference[oaicite:8]{index=8}

- **clibeuip.c** : version client autonome de test pour envoyer des commandes BEUIP au serveur. :contentReference[oaicite:9]{index=9}

## Ce qui a été fait
- découpage du code en fonctions plus courtes pour améliorer la lisibilité et la maintenance ;
- séparation claire entre le shell (`biceps`), la gestion des commandes (`gescom`) et le réseau (`creme`) ;
- ajout des commandes internes `beuip` et `mess` ;
- prise en charge des pipes et des redirections ;
- compilation pensée pour respecter une compilation stricte avec `-Wall -Werror`. :contentReference[oaicite:10]{index=10} :contentReference[oaicite:11]{index=11}

## Compilation
Exemple de compilation sous Linux :

```bash
gcc -Wall -Werror -std=c11 -D_GNU_SOURCE biceps.c gescom.c creme.c -lreadline -o biceps


./biceps
help
pwd
ls | wc -l
echo test > f.txt
beuip start alice
mess list
mess to alice bonjour
beuip stop

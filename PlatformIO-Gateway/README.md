# HydroponX — Module Gateway (ESP32)

Firmware de l'ESP32 « Module Gateway » du système hydroponique HydroponX.
Ce module fait le pont entre le **bus CAN** et un **broker MQTT** (via Wi-Fi) :

- il écoute les mesures envoyées par le [Module Capteur](../PlatformIO-Capteur/README.md) et les republie sur des topics MQTT ;
- il souscrit à des topics de commande MQTT pour piloter deux relais (pompes).

---

## Structure du projet

```
PlatformIO-Gateway/
├── platformio.ini              Carte, framework, vitesse série, dépendances, env OTA
├── secrets.ini.example         Modèle de secrets.ini (mot de passe et adresse OTA, ignoré par git)
├── src/
│   ├── main.cpp                Programme principal : setup() / loop(), routage CAN ↔ MQTT, tableau de bord
│   ├── WebPage.h               Page HTML/JS du tableau de bord (servie sur "/")
│   └── Config.h                Nom d'appareil, broches, topics MQTT, débit et IDs CAN, NTP
└── lib/                        Bibliothèques locales (une classe par dossier)
    ├── CANManager/             CANManager.h / .cpp        → bus CAN (TWAI)
    ├── ESPConnect/             ESPConnect.h / .cpp        → Wi-Fi (portail captif) + client MQTT
    └── RelayController/        RelayController.h / .cpp   → sorties relais
```

Chaque dossier de `lib/` est compilé par PlatformIO comme une bibliothèque indépendante : son en-tête est trouvé automatiquement quand `main.cpp` fait `#include "<Nom>.h"`, sans réglage dans `platformio.ini`.
Les dépendances d'ESPConnect (AsyncTCP, ESPAsyncWebServer) sont téléchargées via `lib_deps`.

---

## Vue d'ensemble

```
                      ┌─────────────── ESP32 Gateway ───────────────┐
 Bus CAN ──► Transceiver ──► CANManager ──► traiterCanMsg() ──► ESPConnect ──(Wi-Fi)──► Broker MQTT
                      │                                             │
                      │   RelayController ◄── onMqttMessage() ◄─────┘◄── hydro1/cmd/#
                      └──────┬──────────────┬───────────────────────┘
                          Relais 1       Relais 2
                         (GPIO 32)      (GPIO 33)
```

---

## Fonctionnement du programme

### `setup()`
1. Ouvre le port série (9600 bauds) pour les logs.
2. **Relais** : configure les deux sorties et met les relais à l'arrêt.
3. **CAN** : démarre le bus à 500 kbit/s sur RX = GPIO 16, TX = GPIO 17. En cas d'échec, le programme se bloque dans une boucle infinie.
4. **Wi-Fi + MQTT** (ESPConnect) : enregistre le callback `onMqttMessage`, déclare la souscription à `hydro1/cmd/#` (QoS 1, renouvelée à chaque reconnexion) puis démarre ESPConnect avec le nom d'appareil `hydro1`. Le démarrage n'est **pas bloquant**.

### `loop()`
La boucle tourne en continu, sans délai :

1. `espConnect.loop()` : connexion et reconnexion Wi-Fi, client MQTT, bouton de réinitialisation et appel des callbacks.
2. `can.receive()` (non bloquant) : si une trame CAN est disponible, elle est passée à `traiterCanMsg()`.

### Configuration Wi-Fi et MQTT
Les identifiants ne sont plus dans le code : ils sont saisis depuis le navigateur et stockés en flash (NVS).

1. **Premier démarrage** : l'ESP32 ouvre le point d'accès ouvert `HydroponX-Setup`. S'y connecter, puis choisir le réseau Wi-Fi sur la page qui s'ouvre (ou http://192.168.1.1).
2. **MQTT** : une fois l'ESP32 connecté au Wi-Fi, ouvrir `http://<ip-esp32>/status`, cocher *Activer la connexion MQTT* et saisir le broker (`mqtt://`, port 1883), l'utilisateur et le mot de passe.
3. **Réinitialiser le Wi-Fi** : maintenir le bouton BOOT (GPIO 0) 2 s.

### Mise à jour par le réseau (OTA)
`espConnect.enableOTA()` active ArduinoOTA (port 3232, protégé par mot de passe) dès que le Wi-Fi est connecté. Il n'est pas disponible sur le portail de configuration. Au début d'un téléversement, l'ESP32 publie `offline`, puis redémarre sur le nouveau firmware.

Voir le [README d'ESPConnect](lib/ESPConnect/README.md) pour le détail.

### CAN → MQTT : `traiterCanMsg()`
L'identifiant de la trame détermine son décodage et le topic de publication :

| ID CAN  | Décodage      | Topic MQTT            | Payload publié              |
|---------|---------------|-----------------------|-----------------------------|
| `0x101` | `decodeFloat` | `hydro1/waterTemp`    | température, 2 décimales    |
| `0x102` | `decodeFloat` | `hydro1/waterEc`      | conductivité, 2 décimales   |
| `0x103` | `decodeFloat` | `hydro1/waterLevel`   | distance en cm, 2 décimales |
| `0x104` | `decodeBool`  | `hydro1/waterPresent` | `1` ou `0`                  |

À chaque trame `0x103`, si les niveaux haut et bas de la cuve sont configurés (voir [Remplissage de la cuve](#remplissage-de-la-cuve)), le remplissage est aussi publié sur `hydro1/waterLevelPct` : un entier de `0` à `100`. Il est également republié dès qu'une nouvelle configuration est enregistrée.

Les messages sont publiés en QoS 0, non retenus, uniquement si le broker est connecté. Un ID inconnu est simplement signalé sur le port série.

> Remarques : les valeurs sont relayées telles quelles. La conductivité est calculée en µS/cm par le Module Capteur, le niveau est une distance capteur → surface (et non un pourcentage), et les valeurs d'erreur des capteurs (`-127` pour la température, `-1` pour le sonar) sont publiées sans filtrage.

### MQTT → relais : `onMqttMessage()`

| Topic             | Payload        | Action                        |
|-------------------|----------------|-------------------------------|
| `hydro1/cmd/out1` | `ON` ou `1`    | Relais 1 (GPIO 32) en marche  |
| `hydro1/cmd/out1` | autre valeur   | Relais 1 à l'arrêt            |
| `hydro1/cmd/out2` | `ON` ou `1`    | Relais 2 (GPIO 33) en marche  |
| `hydro1/cmd/out2` | autre valeur   | Relais 2 à l'arrêt            |

Tout autre topic sous `hydro1/cmd/` est ignoré.

### Topic d'état

| Topic           | Payload   | Quand                                         |
|-----------------|-----------|-----------------------------------------------|
| `hydro1/status` | `online`  | Publié (retenu) à la connexion au broker puis toutes les 60 s |
| `hydro1/status` | `offline` | Publié par le broker (Last Will) à la perte de connexion |

Ce topic est géré par ESPConnect : `<nom d'appareil>/status`.

### Tableau de bord web
Une fois connecté au Wi-Fi, l'ESP32 sert un tableau de bord sur **http://&lt;ip-esp32&gt;/** (la page de statut reste sur `/status`). Écrit en JavaScript sans bibliothèque ([`src/WebPage.h`](src/WebPage.h)), il affiche :

- la dernière valeur de chaque capteur reçue par CAN, avec sa date et heure de réception ;
- l'état de la connexion au broker MQTT (connecté, connexion…, erreur, désactivé) ;
- la date et l'heure du dernier message CAN et l'état de la réception (capteur OK / muet après 3 min) ;
- l'état des deux relais, avec un bouton pour les démarrer ou les arrêter ;
- la température et la conductivité de l'eau sous forme de jauges en demi-arc, chacune entre un min et un max configurables (l'arc passe en rouge hors plage) ;
- une section **Configuration** avec trois cartes : *Niveau eau* (niveau mesuré, pourcentage de remplissage et réglage des niveaux haut et bas) , *Température eau* et *Conductivité eau* (valeur mesurée et réglage du min/max de la jauge).

#### Remplissage de la cuve
Le sonar est en haut de la cuve et mesure la distance jusqu'à la surface de l'eau. On règle deux distances :

- **niveau haut** : distance mesurée quand la cuve est pleine (la plus petite) ;
- **niveau bas** : distance mesurée quand la cuve est vide (la plus grande).

Remplissage (%) = (niveau bas − distance mesurée) / (niveau bas − niveau haut) × 100, borné entre 0 et 100. Les deux valeurs sont enregistrées en NVS (espace `hydro_cfg`, clés `lvlHigh` et `lvlLow`) et rechargées au démarrage. La page envoie `config:<haut>:<bas>` ; l'ESP32 vérifie les valeurs (entre 0 et 500 cm, bas > haut) et répond au seul client demandeur par `{"cfgResult":true|false,"cfgMessage":"…"}`.

#### Jauges de température et de conductivité
La plage de chaque jauge (min et max, max > min) est réglée dans sa carte de configuration et enregistrée en NVS (espace `hydro_cfg`), puis rechargée au démarrage :

| Jauge | Bornes de saisie | Clés NVS | Commande WebSocket | `cfgTarget` |
|---|---|---|---|---|
| Température | -20 à 80 °C | `tMin`, `tMax` | `tempcfg:<min>:<max>` | `temp` |
| Conductivité | 0 à 10000 µS/cm | `ecMin`, `ecMax` | `eccfg:<min>:<max>` | `ec` |

La réponse a la même forme que pour les niveaux (`{"cfgResult":…,"cfgTarget":…,"cfgMessage":"…"}`, `cfgTarget` valant `level` pour les niveaux). Tant que la plage n'est pas configurée, la jauge affiche la valeur sans arc.

Les mises à jour arrivent en direct par le WebSocket `/ws` : l'ESP32 diffuse l'état complet (JSON) à chaque message CAN, changement de relais (depuis la page ou MQTT), changement de la connexion au broker ou changement d'état de la réception. La page envoie `get` à la connexion, `config:<haut>:<bas>`, `tempcfg:<min>:<max>` et `eccfg:<min>:<max>` pour la configuration, puis `relay1:on`, `relay1:off`, `relay2:on`, `relay2:off`. Elle se reconnecte seule si la liaison est perdue.

Les mesures ne sont gardées qu'en mémoire : après un redémarrage, la page affiche « — » jusqu'à la prochaine trame (au plus 60 s).

### Heure (NTP)
Dès que le Wi-Fi est connecté, l'heure est synchronisée par NTP (`be.pool.ntp.org`, puis `pool.ntp.org`) sur le fuseau de Bruxelles (CET/CEST, heure d'été automatique). Tant que l'heure n'est pas synchronisée, les réceptions ne sont pas horodatées et la page l'indique.

---

## Détail des bibliothèques et fichiers

### `CANManager` — bus CAN (TWAI)
*Dossier : [`lib/CANManager`](lib/CANManager)*

Classe identique à celle du Module Capteur : encapsule le contrôleur CAN intégré de l'ESP32 (`driver/twai.h`) relié à un transceiver SN65HVD230.
- `begin(rx, tx, baudrate)` : 250 k, 500 k ou 1 Mbit/s, mode normal, aucun filtre (toutes les trames sont acceptées).
- `receive(msg)` : lecture non bloquante d'une trame dans la file du driver.
- `decodeBool` (1 octet), `decodeFloat` (4 octets IEEE 754), `decodeInt16` / `decodeInt32` (big-endian).
- `setFilterRange()` / `setFilterMask()` permettent un filtrage matériel (à appeler avant `begin()`), non utilisé pour l'instant.

### `ESPConnect` — Wi-Fi et MQTT
*Dossier : [`lib/ESPConnect`](lib/ESPConnect)* — voir son [README](lib/ESPConnect/README.md).

- portail captif de configuration Wi-Fi, identifiants en NVS, reconnexion automatique ;
- page `/status` (état, configuration MQTT à chaud) ;
- client MQTT `esp-mqtt` (TCP/TLS/WS/WSS), statut `online`/`offline` avec Last Will ;
- souscriptions mémorisées et renouvelées à chaque reconnexion ; `publish()` avec surcharges (`float` → 2 décimales).

### `RelayController` — sorties relais
*Dossier : [`lib/RelayController`](lib/RelayController)*

- Relais **actifs à l'état bas** (`LOW` = relais enclenché).
- `begin()` configure la broche en sortie et coupe le relais.
- `turnOn()`, `turnOff()`, `toggle()`, `pulse(ms)` (bloquant), `isOn()`, `getStateString()`.

---

## Configuration — [`src/Config.h`](src/Config.h)

| Constante                 | Valeur par défaut | Rôle                                   |
|---------------------------|-------------------|----------------------------------------|
| `CONFIG_DEVICE_NAME`      | `hydro1`          | Nom d'appareil (hostname, client MQTT, topic de statut) |
| `CONFIG_AP_NAME`          | `HydroponX-Setup` | Point d'accès du portail de configuration |
| `CONFIG_OTA_PASSWORD`     | `secrets.ini`     | Mot de passe OTA (injecté par `build_flags`) |
| `CONFIG_OTA_PORT`         | 3232              | Port OTA                               |
| `CONFIG_PIN_CAN_TX`       | 17                | TX vers le transceiver CAN             |
| `CONFIG_PIN_CAN_RX`       | 16                | RX depuis le transceiver CAN           |
| `CONFIG_PIN_RELAY1`       | 32                | Relais pompe 1                         |
| `CONFIG_PIN_RELAY2`       | 33                | Relais pompe 2                         |
| `CONFIG_BAUDRATE`         | 9600              | Vitesse du port série                  |
| `CONFIG_TOPIC_*`          | `hydro1/...`      | Topics de mesures et de commandes      |
| `CONFIG_CAN_BAUDRATE`     | 500000            | Débit du bus CAN (bit/s)               |
| `CONFIG_CAN_ID_*`         | `0x101`–`0x104`   | Identifiants des trames de mesure      |

Le débit CAN et les identifiants doivent rester identiques à ceux du `Config.h` du Module Capteur.

Le câblage complet est décrit dans le [README principal](../README.md#câblage-1).

---

## Compilation et téléversement (PlatformIO)

Carte : `esp32dev`, framework Arduino. Bibliothèques déclarées dans `platformio.ini` (téléchargée automatiquement à la première compilation) :

```ini
monitor_speed = 9600
lib_deps =
    ESP32Async/AsyncTCP @ 3.5.0
    ESP32Async/ESPAsyncWebServer @ 3.12.0
```

### Secrets (obligatoire)
Le mot de passe OTA n'est pas dans le code. Créer `secrets.ini` (ignoré par git) à partir du modèle, puis le renseigner :

```bash
cp secrets.ini.example secrets.ini
```

```ini
[secrets]
ota_password = mon-mot-de-passe   ; compilé dans le firmware et utilisé pour le téléversement
ota_host = 192.168.1.50           ; IP de l'ESP32 (visible sur /status) ou son nom DNS
```

Sans ce fichier, PlatformIO s'arrête avec l'erreur `No section: 'secrets'`.

### Commandes usuelles
Premier flash par USB :

```bash
pio run -t upload
```

```bash
pio device monitor
```

Mises à jour suivantes par le réseau (OTA) :

```bash
pio run -e esp32dev_ota -t upload
```

Le mDNS n'est pas activé : `ota_host` doit être l'adresse IP de l'ESP32 ou le nom que lui donne le DNS du routeur (`hydro1`).

### Table de partitions
Le firmware utilise la table `min_spiffs.csv` (`board_build.partitions` dans `platformio.ini`) : deux emplacements d'application de 1,875 Mo (OTA conservé) au lieu de 1,25 Mo avec la table par défaut. Le système de fichiers SPIFFS, inutilisé, passe de 1,4 Mo à 128 Ko. Le firmware occupe ainsi environ 57 % de l'emplacement au lieu de 86 %.

La NVS (Wi-Fi, MQTT, niveaux de la cuve, plages des jauges) garde la même adresse et la même taille : la configuration est conservée lors du passage à cette table.

> **Important** : l'OTA ne réécrit pas la table de partitions. Après un changement de table, le premier téléversement doit se faire **par USB** (`pio run -t upload`) ; les suivants peuvent de nouveau passer par l'OTA.

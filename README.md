# 🧠 OpenFrisquetVisio

Emulation complète du module **Frisquet Connect**, **sonde Extérieure** ou encore **satellite d'ambiance** sur base **Heltec ESP32 WiFi LoRa 32 (SX1262)** ou **LilyGo/TTGO LoRa32 V2.1 (SX1276, 868 MHz)**.
Ce projet permet à un ESP32 de dialoguer directement avec votre chaudière Frisquet,  
de récupérer les informations en temps réel et de les exposer à **Home Assistant via MQTT**.

---

## 🚀 Fonctionnalités principales

### 🔧 Emulation Frisquet Connect
- Récupération des informations chaudière :
  - Température **ECS (eau chaude sanitaire)**
  - Température **corps de chauffe (CDC)**
  - Température **extérieure**
  - **Pression** du circuit (bar)
  - **Consommation gaz** ECS et chauffage (veille, et cumul de l'année en cours utilisable dans le tableau de bord Énergie de Home Assistant)
  - **Affichage et séléction du mode ECS** (Max, Eco, Eco Horaires Eco+, Eco+ Horaires, Stop)
- **Mode Connect passif** : écoute des échanges chaudière sans émettre de trame (utile si une box Connect est déjà installée).
- Gestion des **zones 1, 2 et 3** :
  - Température **départ eau**
  - Température **ambiante** (si source Connect)
  - Température **consigne**
  - **Configuration des consignes** pour chaque mode :
    - Réduit
    - Hors gel
    - Confort
  - **Sélection du mode actif** (Auto, Confort, Réduit, Hors Gel)

En Connect virtuel actif, la version du firmware chaudière est lue une seule
fois au démarrage (après association), à l'adresse `0x7541` sur deux mots BCD.
Les puissances instantanées ECS et chauffage sont divisées par 10 avant
`19.02.0000`, et interprétées directement en kW à partir de cette version.
Une lecture impossible ou invalide conserve la division par 10 et produit un
message dans les journaux. Cette règle de version reste à confirmer sur matériel ;
en mode Connect passif, la même règle est appliquée dès que la lecture de
`0x7541` par la box physique est captée. En attendant, la division par 10 est
conservée. Aucune requête supplémentaire n’est émise en passif.

### 🌡️ Emulation de la sonde extérieure
Deux modes possibles :
- Lecture **réelle** via une sonde **DS18B20**
- Lecture **virtuelle** via **MQTT**, permettant d’utiliser la température issue de la météo via un capteur HA.

### Gestion des satellites (utile si chaudière non-compatible Connect)
- Gestion des **zones 1, 2 et 3** :
  - Température **ambiance**
  - Température **consigne**
  - **Configuration d'un boost consigne** (écrasement de la consigne envoyé par le satellite)
  - **Affichage du mode actif** (Auto, Confort, Réduit, Hors Gel)

En mode satellite physique, les réponses de neuf octets à une lecture d'un mot
(par exemple `A033` sur un satellite ancien) sont prises en charge : ambiance,
consigne et mode proviennent de la trame du satellite. La date et l'état chaudière
ne sont actualisés par cet échange que lorsqu'il contient le grand bloc zones.

Les satellites virtuels utilisent un cycle fixe de 10 minutes, sur l'heure
chaudière : Z1 de `HH:x0:30` à `HH:x0:54`, Z2 de `HH:x0:54` à `HH:x1:18`,
Z3 de `HH:x1:18` à `HH:x1:42` (borne de fin exclue). Une modification locale
de consigne ou de mode déclenche aussi un envoi direct sans attendre le créneau,
sans décaler le calendrier périodique. Après l'échec de cet échange direct,
les prochains essais attendent le créneau de la zone.
Les réessais périodiques sont autorisés dans ce créneau,
puis reportés au cycle suivant ; après un échange réussi, la zone attend aussi
le prochain cycle. Une marge de sécurité en fin de fenêtre évite de déborder
sur la zone suivante. La mise à l'heure initiale se fait également dans le
créneau ; avant synchronisation, le cycle utilise le temps depuis le démarrage.

### 🧩 Intégration Home Assistant (MQTT Discovery)
- Découverte automatique de tous les capteurs et entités :
  - Capteurs de température, de consommation, d’état de zones
  - Sélecteurs de modes
  - Commandes de consigne et interrupteurs (Boost, associations, etc.)
- Entités disponibles immédiatement dans Home Assistant
- **État chaudière** regroupe l'activité : Chauffage, Chauffage ECS ou Veille (Inconnu si les données manquent). Cet état utilise uniquement les indicateurs de fonctionnement et le mode reçus par radio. **Anomalie chaudière** reste un capteur binaire indépendant ; une anomalie ne remplace plus l'activité affichée. L'ancien capteur « Mode de fonctionnement » est retiré de la découverte MQTT. Adapter les automatisations qui utilisaient ce capteur ou l'état « Fonctionnement ».

- Le thermostat propose **Auto**, **Dérogation Confort**, **Dérogation Réduit**, **Confort**, **Réduit**, **Hors Gel** et **Boost**. Auto et ses dérogations sont affichés en mode HVAC `auto` ; les régimes permanents et Boost en `heat`. Hors Gel conserve la protection et ne correspond pas à un arrêt.
- Le capteur **Mode actif** conserve le détail du mode, y compris en écoute seule. Le capteur **Régime actif** indique Confort, Réduit ou Hors Gel. Boost applique une seule fois le supplément configuré à la consigne Confort, dans la limite de 30 °C. Modifier la consigne du thermostat ajuste le profil actif ; en Boost, la consigne affichée inclut déjà le supplément.
- Pour un satellite physique, sans Connect actif ni écrasement radio activé, le thermostat reste en lecture seule. Pour un satellite physique ou le Connect, un mode demandé est publié après retour radio ou réponse réussie ; le satellite virtuel publie son état local.
- Avec un satellite virtuel, définir le programme depuis **Programmation** (`/programming`). Auto nécessite un programme connu et l'heure chaudière synchronisée. Les dérogations locales prennent fin au prochain changement Confort/Réduit ; un programme constant ne permet pas de dérogation temporaire. Leur échéance est conservée au redémarrage. Choisir Auto ou modifier le programme local annule la dérogation. Avec le Connect, la gestion du programme et de la fin de dérogation reste confiée au système distant.
- Les topics `zN/mode/set` acceptent les commandes `Confort` et `Réduit`, ainsi que les anciens noms `Confort permanent` et `Réduit permanent` pour compatibilité. Les états publiés utilisent les libellés `Confort` et `Réduit`.

### 🌐 Portail Web intégré
- Configuration du **WiFi** et du **MQTT**
- **Apparence du portail** : choix Clair, Sombre ou Auto dans **Paramètres → Système**. Auto utilise l’heure locale du navigateur : clair de 7 h à 20 h, sombre le reste du temps. Le choix est appliqué immédiatement sur toutes les pages, connexion comprise, et mémorisé par navigateur sans redémarrage de l’appareil.
- **Programmation hebdomadaire** : créneaux Confort/Réduit de 30 minutes, copie de journées et sauvegarde persistante pour les zones pilotées par un Connect actif ou un satellite virtuel. Accessible depuis le tableau de bord ou `/programming`.
- **Satellite virtuel** (`/satellite`) : consignes Confort, Réduit, Hors Gel et supplément Boost, mode (Auto, Confort, Réduit, Hors Gel, Boost, dérogations), température ambiante et état en direct, sans Home Assistant ni MQTT. Voir [Pilotage du satellite virtuel depuis le portail](#-pilotage-du-satellite-virtuel-depuis-le-portail).
- Visualisation des **logs**
- Informations système et réseau
- Envoi de trame radio personnalisée (debug)
- Lecture de zones mémoire (debug)

Les pages du portail se trouvent dans le dossier **`web/`**. Lors d'une compilation
PlatformIO, le script `tools/generate_web_assets.py` les transforme en ressources
C++ stockées dans le firmware : il y remplace le marqueur
`{{OPENFRISQUETVISIO_VERSION}}` par la version du firmware, c’est-à-dire la date
et l’heure de compilation au format `AA.MM.JJ.HHmm`, puis les compresse en gzip.
Cette version s’affiche en bas des pages.

La programmation est envoyée avec le bloc complet de configuration de la zone au
prochain cycle du Connect. Son utilisation nécessite le mode Auto ; enregistrer
la semaine ne change pas le mode de chauffage. Les zones en écoute passive ou
pilotées par un satellite virtuel sont affichées en lecture seule.

Les tests du codage des demi-heures et de la sauvegarde se lancent avec
`node --test tests/programming.test.mjs` et
`python3 tests/test_programming_state.py` (compilateur C++ requis).

### 🛰️ Pilotage du satellite virtuel depuis le portail

La page **Satellite virtuel** (`/satellite`, lien sur le tableau de bord dès
qu'une zone utilise un satellite virtuel) affiche une carte par zone activée :

- **État en direct** (rafraîchi toutes les 5 s) : consigne active, régime actif
  (Confort/Réduit/Hors Gel), mode actif, température ambiante et âge de la
  dernière mesure, dérogation en cours et son échéance (heure chaudière),
  dernier envoi radio.
- **Mode** : Auto, Confort, Réduit, Hors Gel, Boost, Dérogation Confort,
  Dérogation Réduit. Même logique que le thermostat MQTT (`Zone::appliquerPreset`) :
  Auto et les dérogations exigent un programme connu et l'heure chaudière.
- **Températures** : Confort, Réduit, Hors Gel (5 à 30 °C, pas de 0,5 °C,
  Hors Gel ≤ Réduit ≤ Confort) et supplément Boost (0,5 à 5 °C ; consigne Boost
  plafonnée à 30 °C).
- **Température ambiante** : mesure transmise par le satellite virtuel, saisie à
  la main ou poussée par l'API.

Les changements de consigne et de mode sont persistés en NVS et envoyés aussitôt
à la chaudière (envoi direct du satellite virtuel) ; la température ambiante
part au prochain créneau du cycle de 10 minutes, pour ne pas émettre à chaque
mesure. Les zones Connect, en écoute passive ou pilotées par un satellite
physique restent en lecture seule sur cette page.

Les commandes MQTT (`zN/temperatureConfort/set`, `zN/temperatureReduit/set`,
`zN/temperatureHorsGel/set`, `zN/temperatureBoost/set`,
`zN/temperatureAmbiante/set`, `zN/mode/set`) et le portail appellent les mêmes
fonctions de `Zone` : une valeur hors bornes, hors pas de 0,5 °C ou qui
inverserait l'ordre Hors Gel ≤ Réduit ≤ Confort est désormais **refusée** (elle
était auparavant bornée). Par MQTT, modifier une seule valeur à la fois peut
donc demander un ordre précis (par exemple baisser Réduit avant Confort).

#### API REST

| Méthode | Chemin | Rôle |
|---|---|---|
| `GET` | `/satellite` | Page de pilotage |
| `GET` | `/api/satellite` | État et réglages des trois zones (JSON) |
| `POST` | `/api/satellite` | Modifier une zone (JSON ou formulaire) |

Champs du `POST` (tous facultatifs sauf `zone` ; un champ absent reste
inchangé) : `zone` (1 à 3), `comfort`, `reduced`, `frostProtection`,
`boostOffset`, `ambient`, `mode` (`Auto`, `Confort`, `Réduit`, `Hors Gel`,
`Boost`, `Dérogation Confort`, `Dérogation Réduit`). Les températures et le mode
sont vérifiés avant toute modification. Réponse : `{"ok":true,"zone":{…}}`, ou
`{"ok":false,"err":"…"}` avec le code 400 (valeur invalide), 401
(authentification) ou 409 (zone en lecture seule, Auto/dérogation indisponible).

Les pages utilisent la session du portail. Pour un script ou une passerelle de
capteurs, `/api/satellite` accepte aussi l'authentification **HTTP Basic** avec
le mot de passe du portail (nom d'utilisateur libre ; 5 échecs bloquent 30 s,
comme la page de connexion) :

```bash
# Pousser la mesure d'un capteur Zigbee vers la zone 1
curl -u ofv:MOT_DE_PASSE -H 'Content-Type: application/json' \
     -d '{"zone":1,"ambient":19.6}' http://192.168.1.184/api/satellite
# Lire l'état
curl -u ofv:MOT_DE_PASSE http://192.168.1.184/api/satellite
```

⚠️ **Sécurité** : le portail est en HTTP simple. Le mot de passe (formulaire ou
Basic) et les cookies circulent en clair sur le réseau local. Changez le mot de
passe par défaut `admin`, n'exposez jamais le portail sur Internet (pas de
redirection de port) et préférez un VPN pour un accès distant. Toute personne
qui connaît le mot de passe peut piloter le chauffage et installer un firmware.

#### MQTT facultatif

Laisser l'hôte MQTT vide (**Paramètres → MQTT**) désactive MQTT : aucune
tentative de connexion, le tableau de bord indique « MQTT désactivé ». Avec un
hôte renseigné mais injoignable, une tentative a lieu toutes les 15 s et peut
bloquer jusqu'à ~3 s.

### 📡 Passerelle Zigbee multi-sondes (ESP32-H2 en UART1)

Sur Heltec WiFi LoRa 32 V3/V4, un **ESP32-H2 SuperMini** configuré en coordinateur
Zigbee autonome ([esp32h2-zigbee-uart](https://github.com/francois-baptiste/esp32h2-zigbee-uart))
peut être relié directement sur `Serial1` (`115200` bauds, `8N1`). OpenFrisquetVisio
devient alors une passerelle Zigbee → MQTT complète (avec Home Assistant Auto-Discovery)
et peut alimenter chaque zone avec la sonde de son choix, sans LiXee-Box.

- `GPIO19` = RX Heltec (relié au TX / `GPIO24` de l'ESP32-H2)
- `GPIO20` = TX Heltec (relié au RX / `GPIO23` de l'ESP32-H2)

**Trames reçues** (une ligne JSON par trame, 511 caractères maximum, lecture non bloquante) :
- mesures par sonde, éventuellement partielles :
  `{"ieee":"00158d0001234567","src":"0xF5CE","ep":1,"temp":21.6,"unit":"C"}`,
  puis `"hum"` (%), `"press"` (hPa), `"batt"` (%) et `"volt"` (mV). Une trame qui ne
  contient que `hum` ou `batt` met à jour ce champ sans écraser la température.
  Plages acceptées : `-30..+60 °C`, `0..100 %`, `300..1200 hPa`. Le format historique
  `{"temp":20.5,"unit":"C"}` sans identité reste accepté (sonde `default`) ;
- événements `{"event":"device_joined"|"device_ready"|"device_left",…}` ;
- réponse à `{"cmd":"devices"}` : une ligne `{"device":{…}}` par sonde (modèle,
  fabricant…), puis `{"status":"devices_end","count":N}` ;
- réponses `status` / `error`. Les logs de démarrage non-JSON sont ignorés.

**Registre des sondes** : jusqu'à 12 sondes en RAM, indexées par IEEE (à défaut,
par adresse courte `src`, puis `default`). Quand le registre est plein, la sonde
entendue le moins récemment est oubliée, sauf si elle alimente une zone. Les noms
personnalisés sont stockés en NVS. Une sonde sans nouvelle trame depuis le délai
d'expiration (15 min par défaut) passe hors ligne.

**Zones** : en mode **Satellite virtuel (sonde Zigbee)**, chaque zone choisit sa sonde
dans **Paramètres → Chaudière** : une sonde précise (IEEE), ou `auto` (dernière
température reçue, toutes sondes confondues, comportement mono-sonde historique),
ou une **fusion** de 2 à 6 sondes : minimum, maximum ou moyenne de leurs
températures (par exemple la plus froide de deux chambres). Côté API, la source
s'écrit `min:<ieee>,<ieee>`, `max:…` ou `avg:…`. Sans mesure valide de la source
pendant le délai d'expiration, la température ambiante de la zone est invalidée ;
pour une fusion, une sonde muette est simplement écartée du calcul et la zone
n'expire que lorsque plus aucune de ses sondes n'est valide.

**MQTT** (même connexion et même préfixe que le reste d'OpenFrisquetVisio, `frisquet` par défaut) :

| Topic | Contenu |
|-------|---------|
| `<prefix>/zigbee/<ieee>/state` | JSON consolidé (retain) : `ieee`, `name`, `model`, `manufacturer`, `src`, `temp`, `hum`, `press`, `batt`, `volt` |
| `<prefix>/zigbee/<ieee>/availability` | `online` / `offline` (retain) |
| `<prefix>/zigbee/coordinator/status` | réponses `status` de l'ESP32-H2 (retain pour la réponse complète à `status`) |
| `<prefix>/zigbee/cmd` | commandes entrantes : `status`, `devices`, `permit_join` ou `{"cmd":"permit_join","duration":60}`. `factory_reset` n'est **jamais** relayé depuis MQTT |
| `homeassistant/sensor/ofv_zb_<ieee>_<métrique>/config` | discovery (retain) de `temperature`, `humidity`, `pressure`, `battery`, `voltage`, publiée à la première valeur de chaque métrique et à chaque reconnexion. Les entités sont regroupées par sonde dans un device `ofv_zb_<ieee>`, rattaché à OpenFrisquetVisio (`via_device`) |

Seules les sondes identifiées par leur IEEE sont publiées sur MQTT. L'entité
historique `temperatureZigbee` (dernière température reçue) est conservée.

**Portail** : le tableau de bord liste les sondes (nom éditable, IEEE, modèle,
température, humidité, pression, batterie, ancienneté) avec les boutons *Statut H2*,
*Rafraîchir les sondes* (`devices`), *Permit Join* et *Inverser RX/TX*. Les mêmes
réglages sont disponibles via l'API `GET` / `POST /api/zigbee` (`cmd`, `duration`,
`zone1Sensor`…`zone3Sensor`, `aliasKey` + `alias`).

### 🔁 Mise à jour OTA
- Portail : **Paramètres → Système → Mise à jour du firmware**.
- ArduinoOTA (port 3232) utilise le mot de passe du portail. Changez `admin`
  pour protéger les deux accès.

Téléchargez [`espota.py`](https://github.com/espressif/arduino-esp32/blob/master/tools/espota.py)
avec le bouton **Download raw file**, puis lancez-le depuis un terminal.
Le script demande le mot de passe du portail :

```bash
python3 /chemin/vers/espota.py -i 192.168.1.184 -f .pio/build/heltec_wifi_lora_32_V3/firmware.bin
```

Adaptez le chemin, l’adresse et l’environnement de compilation.
`pio run -t upload` utilise le script fourni par PlatformIO ; les anciennes
versions ne proposent pas cette saisie du mot de passe.

---

## 🧰 Matériel nécessaire

| Composant | Description | Remarques |
|------------|-------------|-----------|
| 🧠 Heltec ESP32 WiFi LoRa 32 V3/V4 (SX1262) | Carte principale | Module **SX1262** |
| 🧠 LilyGo/TTGO LoRa32 V2.1 (SX1276) | Alternative | Version **868 MHz** |
| 🌡️ DS18B20 (optionnel) | Sonde de température | GPIO **33** sur Heltec, GPIO **13** sur LilyGo |
| 🔩 Résistance 4,7 kΩ | Pull-up pour DS18B20 | Entre **VCC** et **DATA** |
| ☕ Café | Indispensable | Pour le développeur 😁 |

---

## ⚙️ Configuration et installation

### 1️⃣ Préparation du firmware

Avant le flash :
- Ouvrir le fichier **`include/Board.h`**
  et vérifier / modifier les options selon vos besoins :

| Option | Description |
|---------|-------------|
| `DS18B20_PIN` | GPIO utilisé (33 sur Heltec, 13 sur LilyGo) |

---

### 2️⃣ Flash du firmware

- Connecter la carte via **USB**
- Compiler et téléverser avec **PlatformIO**
- Au premier démarrage, le module crée un **point d’accès WiFi**

Les environnements Heltec sont `heltec_wifi_lora_32_V3`,
`heltec_wifi_lora_32_V4` et `heltec_wifi_lora_32_V4_3`. Pour compiler une seule
variante, utiliser `pio run -e <environnement>`. La V4.3 active le front-end
KCT8103L. Les V4 et V4.3 utilisent explicitement `default_16MB.csv`, avec deux
partitions applicatives pour les mises à jour OTA. Si la carte utilise un autre
partitionnement, effectuer un flash USB pour installer cette table avant les
mises à jour OTA.

La CI compile les quatre variantes sur les PR et les pushes vers `main` et
`develop`. Les compilations Heltec V3, V4, V4.3 et LilyGo LoRa32 V2.1 ont chacune
leur propre contrôle GitHub, dans une même matrice. Les tests Python et Node
utilisent un contrôle séparé.

Après un push sur `main`, la CI publie automatiquement une Release uniquement
si les tests et les quatre compilations réussissent. Les PR et les pushes sur
`develop` ne publient pas de Release. Le titre et le tag reprennent la version
des firmwares, par exemple `26.11.09.1830`, et le tag pointe vers le commit exact
compilé. La CI fixe cette version une seule fois, à l'heure de Paris, pour les
quatre cartes : elle correspond aussi à la version embarquée et affichée dans
le portail. Une Release existante portant ce tag n'est pas écrasée.

Les fichiers sont accessibles dans [Releases](https://github.com/FreedomNX/OpenFrisquetVisio/releases) :

| Carte | Binaire |
|---|---|
| Heltec V3 | `firmware-heltec_wifi_lora_32_V3.bin` |
| Heltec V4 | `firmware-heltec_wifi_lora_32_V4.bin` |
| Heltec V4.3 | `firmware-heltec_wifi_lora_32_V4_3.bin` |
| LilyGo LoRa32 V2.1 | `firmware-ttgo_lora32_v21.bin` |

Le fichier `SHA256SUMS` accompagne les binaires. Ils sont destinés aux mises à
jour applicatives (OTA) ; ils ne contiennent ni le bootloader ni la table de
partitions nécessaires pour un premier flash USB.

---

### Variante LilyGo/TTGO LoRa32 V2.1 (SX1276)

Le support reprend le brochage de la [PR #20 de Julien Hammer](https://github.com/FreedomNX/OpenFrisquetVisio/pull/20), adapté à RadioLib 7.8.1 et à la gestion actuelle de réception. Il cible la LoRa32 V2.1 avec **SX1276 en 868 MHz** ; les autres cartes LilyGo peuvent avoir un brochage différent.

L'environnement `ttgo_lora32_v21` est défini dans [platformio.ini](platformio.ini).
Il partage les réglages communs et remplace la carte, les dépendances Heltec et
le mode de téléversement. Il utilise un partitionnement avec OTA et un premier
flash USB. La Heltec V3 reste l'environnement par défaut :

```sh
pio run -e ttgo_lora32_v21
pio run -e ttgo_lora32_v21 -t upload
```

| Signal | GPIO LilyGo |
|---|---|
| SPI SCK / MISO / MOSI | 5 / 19 / 27 |
| Radio NSS / RESET | 18 / 23 |
| Radio DIO0 / DIO1 | 26 / 33 |
| DS18B20 | 13 (microSD inutilisée) |

La bande RX par défaut est **250 kHz** sur SX1276 ; les paramètres du portail proposent les bandes propres à cette puce. Le journal contient au maximum **80 lignes**, et le tampon d'affichage est limité à cette même capacité pour conserver une marge de RAM statique sur l'ESP32 classique, y compris avec la chaîne GCC 14 utilisée par la CI.

La FIFO FSK du SX1276 ne contient que **64 octets**. La réception utilise donc le format variable : un octet de longueur et jusqu'à **63 octets de données**, avec validation matérielle du CRC CCITT (init `0x1D0F`, polynôme `0x1021`, complémenté). Les trames CRC invalides sont journalisées et rejetées. Le CRC reçu est retiré par la puce : la capture brute de 68 octets et la réparation logicielle du SX1262 ne sont pas disponibles sur cette variante. Voir la [documentation Semtech, sections FIFO et CRC](https://cdn.sparkfun.com/assets/7/7/3/2/2/SX1276_Datasheet.pdf).

Compilation et tests du traitement FIFO validés ; association et échanges radio à confirmer sur une carte réelle. Les configurations Heltec conservent la réception brute et la réparation CRC.

---

### 3️⃣ Configuration via le portail web

1. Se connecter au WiFi créé : `OpenFrisquetVisio-Setup`, mot de passe `frisquetconfig`
2. Ouvrir un navigateur sur `192.168.4.1`
3. Saisir le mot de passe du portail : `admin` par défaut, sans identifiant
4. Renseigner :
   - Vos **informations WiFi**
   - Vos **informations MQTT**
   - Vos **Les modules à utiliser**
   - **Mode passif Connect** si une box Connect est déjà présente
5. Sauvegarder → le module redémarre automatiquement

Le mot de passe du portail se modifie dans **Paramètres → Système → Accès au portail**.
Renseigner le nouveau mot de passe et sa confirmation, puis enregistrer.
Laisser les deux champs vides conserve le mot de passe actuel. Il est sauvegardé
sur l’appareil et conservé après redémarrage. Les pages et les API du portail
nécessitent une connexion ; les sessions expirent après 12 heures ou au
redémarrage, et un changement de mot de passe déconnecte toutes les sessions.
Le bouton **Se déconnecter** se trouve dans la même section.

---

### 4️⃣ Association avec la chaudière

L'identifiant radio chaudière (`0x80` ou `0x84`) est détecté automatiquement et
mémorisé avec la configuration : aucune constante à modifier ni recompilation
spécifique n'est nécessaire. L'annonce d'association fournit directement cet
identifiant. Sur une installation déjà associée, le Connect actif et les
satellites virtuels lisent l'heure (`0xA02B`) à l'initialisation (dans leur premier
créneau pour les satellites) : ils essaient d'abord
l'identifiant mémorisé (`0x80` par défaut), puis l'autre si nécessaire. Seule une
réponse correspondant à la requête et contenant une date valide est retenue.
Sans réponse valide, la valeur précédente est conservée.

En écoute passive, l'identifiant est appris à partir d'une réponse correspondant
à une requête observée du Connect physique ou d'un satellite physique, sans
émettre de requête de détection. La valeur détectée est partagée entre les
modules et ajuste également le décalage mémoire `0xC8` du Connect pour `0x84`.

#### 🔹 Module Connect
1. Sur la chaudière : **lancer l’association Connect**  
  a. Accédez au menu de configuration
  b. aller dans "partenaire" puis sur "Ajouter"
  c. Lancez l'association Frisquet Connect. Appuyez sur OK jusqu’à ce que l’écran demande d’associer la Frisquet Connect.
2. Sur le portail ou Home Assistant : activer le bouton **“Associer Connect”**
3. Une fois reconnu, la chaudière commencera à envoyer les données vers le module

#### 🔹 Mode passif Connect (box Connect déjà en place)
1. Activer **“Mode passif Connect”** dans le portail.
2. L’ESP32 **n’émet pas** de trames et **n’associe pas**.
3. Il récupère les informations en **écoutant les réponses chaudière** aux requêtes de la box Connect.

#### 🔹 Sonde extérieure
1. Sur la chaudière : **lancer l’association Sonde Extérieure**
2. Sur le portail ou Home Assistant : activer le bouton **“Associer Sonde Extérieure”**

Si une **DS18B20** est branchée, la température sera lue localement.
Sinon, envoyez la température via MQTT (ex. depuis un capteur météo HA), soit en modifiant l'entité sur HA, soit en publiant sur le topic **“"frisquet/sondeExterieure/temperatureExterieure/set"”**. (si Base Topic est toujours par défault à "frisquet" )

#### 🔹 Récupération du NetworkID (sans association)
1. Sur la chaudière, lancez une **association** :
   - soit une association Connect (ou remplacement)
   - soit **Remplacer Satellite Z1**
2. Sur le portail, cliquez sur **“Récupérer”** à côté du champ NetworkID.
3. Une fois le NetworkID affiché, **annulez l’action** côté chaudière.

---

## 🔄 Fonctionnement général

1. Le module se connecte au **WiFi** et au **broker MQTT**
2. Il **écoute** les trames radio LoRa de la chaudière (mode SX1262)
3. Il **publie** les mesures et états via MQTT
4. Home Assistant les découvre automatiquement via **MQTT Discovery**
5. Les commandes (modes, consignes, associations) envoyées depuis HA  
   sont traduites en trames radio vers la chaudière
6. Les infos satellites hors Connect (consigne boost) envoyées depuis HA  
   sont traduites en trames radio vers la chaudière par écrasement (non visible sur Satellites originaux)

---

## 🔧 Dépannage

| Problème | Cause possible | Solution |
|-----------|----------------|----------|
| Pas de données reçues sur Connect | Changer de consigne sur chacun des satellites de zone pour initialiser le Connect une première fois.

---

## 🧑‍💻 Crédits

Projet développé pour émuler le **Frisquet Connect** avec compatibilité Home Assistant.  
- Firmware basé sur **Arduino / PlatformIO**
- Utilise **RadioLib** (SX1262)
- Intégration **MQTT + Auto-discovery HA**

---

## ☕ Licence

Projet open-source à but expérimental.  
Utilisation à vos risques et périls — aucune affiliation avec Frisquet.  
Mais bon, si ça marche, vous pouvez toujours m’offrir un café ☕ 😉
[!["Buy Me A Coffee"](https://www.buymeacoffee.com/assets/img/custom_images/orange_img.png)](https://www.buymeacoffee.com/freedomnx)

---

**Auteur :** FreedomNX  
**Année :** 2025  
**Plateforme :** ESP32 (Heltec WiFi LoRa 32, SX1262)  
**Compatibilité :** Home Assistant, MQTT, Frisquet Chaudière série Eco Radio Visio  
**Version :** 26.11.09.2010

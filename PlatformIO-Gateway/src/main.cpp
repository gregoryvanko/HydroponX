// board : ESP32 (Arduino core)
//
// Passerelle CAN → MQTT :
//  - ESPConnect gère le Wi-Fi (portail captif, reconnexion) et le client MQTT
//    (configuré depuis la page http://<ip>/status, statut online/offline + LWT) ;
//  - les mesures reçues sur le bus CAN sont publiées sur MQTT ;
//  - les commandes MQTT pilotent les relais ;
//  - un tableau de bord (http://<ip>/) affiche les dernières mesures et permet
//    de piloter les relais, mis à jour en direct par WebSocket ;
//  - l'heure est synchronisée par NTP (heure de Bruxelles) pour horodater
//    les messages CAN reçus ;
//  - le firmware peut être mis à jour par le réseau (OTA, env esp32dev_ota).

#include <Arduino.h>
#include <ESPConnect.h>
#include <Preferences.h>
#include <time.h>
#include "Config.h"
#include "CANManager.h"
#include "RelayController.h"
#include "WebPage.h"

// ── Objets globaux ────────────────────────────────────────────────────────────
CANManager      can;
RelayController relay1(CONFIG_PIN_RELAY1, true);
RelayController relay2(CONFIG_PIN_RELAY2, true);

// ── Dernières mesures reçues (affichées sur le tableau de bord) ───────────────
struct Mesure {
  float  value    = 0;
  bool   valid    = false;  // au moins une mesure reçue depuis le démarrage
  time_t received = 0;      // heure de réception (0 : heure non synchronisée)
};

static Mesure mesureTemp, mesureEc, mesureLevel, mesurePresent;
static time_t lastCanTime = 0;  // heure du dernier message CAN (tous IDs)

// La surveillance CAN est déclarée plus bas
static bool canTimedOut = false;

// ── Configuration de la cuve (persistante, NVS) ───────────────────────────────
// Distances capteur → surface de l'eau, en cm :
//  - niveauHaut : cuve pleine (petite distance)
//  - niveauBas  : cuve vide   (grande distance)
// 0 : non configuré.
static float niveauHaut = 0;
static float niveauBas  = 0;

static bool cuveConfiguree() {
  return niveauHaut > 0 && niveauBas > niveauHaut;
}

static void chargerConfigCuve() {
  Preferences p;
  p.begin(CONFIG_NVS_NAMESPACE, true);
  niveauHaut = p.getFloat("lvlHigh", 0);
  niveauBas  = p.getFloat("lvlLow", 0);
  p.end();
  Serial.printf("[Config] Niveau haut=%.1fcm, bas=%.1fcm\n", niveauHaut, niveauBas);
}

static bool enregistrerConfigCuve(float haut, float bas) {
  Preferences p;
  if (!p.begin(CONFIG_NVS_NAMESPACE, false)) return false;
  bool ok = p.putFloat("lvlHigh", haut) == sizeof(float) &&
            p.putFloat("lvlLow", bas) == sizeof(float);
  p.end();
  if (ok) {
    niveauHaut = haut;
    niveauBas  = bas;
    Serial.printf("[Config] Enregistré : haut=%.1fcm, bas=%.1fcm\n", haut, bas);
  }
  return ok;
}

// Pourcentage de remplissage (0–100), ou -1 si incalculable.
static float pourcentageCuve(float distance) {
  if (!cuveConfiguree() || distance < 0) return -1;
  float pct = (niveauBas - distance) / (niveauBas - niveauHaut) * 100.0f;
  return constrain(pct, 0.0f, 100.0f);
}

// Publie le remplissage sur MQTT (entier, 0–100), si calculable.
static void publierPourcentage(float distance) {
  float pct = pourcentageCuve(distance);
  if (pct < 0) return;
  espConnect.publish(CONFIG_TOPIC_waterLevelPct, (int)lroundf(pct));
  Serial.printf("Remplissage=%.0f%%\n", pct);
}

// ── Plages des jauges (persistantes, NVS) ─────────────────────────────────────
// Bornes min/max des jauges en demi-arc du tableau de bord.
// 0 étant une valeur valide, la présence des clés indique la configuration.
struct PlageJauge {
  const char* cible;      // identifiant côté page ("temp", "ec")
  const char* cleMin;     // clés NVS
  const char* cleMax;
  float       limiteMin;  // bornes de saisie
  float       limiteMax;
  const char* messageLimites;
  float       min;
  float       max;
  bool        configuree;
};

static PlageJauge plageTemp{"temp", "tMin", "tMax", CONFIG_TEMP_LIMIT_MIN, CONFIG_TEMP_LIMIT_MAX,
                            "Valeurs hors limites (-20 à 80 °C)", 0, 0, false};
static PlageJauge plageEc{"ec", "ecMin", "ecMax", CONFIG_EC_LIMIT_MIN, CONFIG_EC_LIMIT_MAX,
                          "Valeurs hors limites (0 à 10000 µS/cm)", 0, 0, false};

static void chargerPlage(PlageJauge& pl) {
  Preferences p;
  p.begin(CONFIG_NVS_NAMESPACE, true);
  pl.configuree = p.isKey(pl.cleMin) && p.isKey(pl.cleMax);
  pl.min = p.getFloat(pl.cleMin, 0);
  pl.max = p.getFloat(pl.cleMax, 0);
  p.end();
  if (pl.configuree) Serial.printf("[Config] Jauge %s : min=%.1f, max=%.1f\n", pl.cible, pl.min, pl.max);
}

static bool enregistrerPlage(PlageJauge& pl, float vMin, float vMax) {
  Preferences p;
  if (!p.begin(CONFIG_NVS_NAMESPACE, false)) return false;
  bool ok = p.putFloat(pl.cleMin, vMin) == sizeof(float) &&
            p.putFloat(pl.cleMax, vMax) == sizeof(float);
  p.end();
  if (ok) {
    pl.min = vMin;
    pl.max = vMax;
    pl.configuree = true;
    Serial.printf("[Config] Enregistré : jauge %s min=%.1f, max=%.1f\n", pl.cible, vMin, vMax);
  }
  return ok;
}

// ── Heure (NTP) ───────────────────────────────────────────────────────────────
static bool ntpStarted = false;

// L'heure est considérée valide une fois postérieure au 1er janvier 2024.
static bool heureSynchronisee() {
  return time(nullptr) > 1704067200;
}

static time_t maintenant() {
  return heureSynchronisee() ? time(nullptr) : 0;
}

// La synchronisation NTP ne peut démarrer qu'une fois le Wi-Fi connecté ;
// elle est ensuite renouvelée automatiquement par le client SNTP.
static void demarrerNtp() {
  if (ntpStarted || !espConnect.isWifiConnected()) return;
  configTzTime(CONFIG_NTP_TZ, CONFIG_NTP_SERVER1, CONFIG_NTP_SERVER2);
  ntpStarted = true;
  Serial.println("[NTP] Synchronisation démarrée (Europe/Bruxelles)");
}

// Format "29/11/2026 14:03:12", ou "" si l'heure est inconnue.
static String formaterHeure(time_t t) {
  if (t == 0) return "";
  struct tm tmLocal;
  localtime_r(&t, &tmLocal);
  char buf[24];
  strftime(buf, sizeof(buf), "%d/%m/%Y %H:%M:%S", &tmLocal);
  return String(buf);
}

// ── Tableau de bord : état envoyé par WebSocket ───────────────────────────────
static String jsonNombre(const Mesure& m, uint8_t decimals) {
  return m.valid ? String(m.value, (unsigned int)decimals) : String("null");
}

static String jsonTexte(const String& s) {
  return "\"" + s + "\"";  // contenu sans caractère à échapper (dates)
}

// État de la connexion au broker : "disabled", "connecting", "connected", "error"
static const char* etatMqtt() {
  switch (espConnect.mqttState()) {
    case ESPConnect::MqttState::Connected:  return "connected";
    case ESPConnect::MqttState::Connecting: return "connecting";
    case ESPConnect::MqttState::Error:      return "error";
    default:                                return "disabled";
  }
}

static String construireEtat() {
  String j;
  j.reserve(400);
  j += "{\"temp\":"    + jsonNombre(mesureTemp, 2);
  j += ",\"ec\":"      + jsonNombre(mesureEc, 2);
  j += ",\"level\":"   + jsonNombre(mesureLevel, 1);
  j += ",\"present\":" + String(mesurePresent.valid ? (mesurePresent.value != 0 ? "true" : "false") : "null");
  j += ",\"tTemp\":"    + jsonTexte(formaterHeure(mesureTemp.received));
  j += ",\"tEc\":"      + jsonTexte(formaterHeure(mesureEc.received));
  j += ",\"tLevel\":"   + jsonTexte(formaterHeure(mesureLevel.received));
  j += ",\"tPresent\":" + jsonTexte(formaterHeure(mesurePresent.received));
  j += ",\"lastCan\":"  + jsonTexte(formaterHeure(lastCanTime));
  j += ",\"canOk\":"      + String(canTimedOut ? "false" : "true");
  j += ",\"timeSynced\":" + String(heureSynchronisee() ? "true" : "false");
  j += ",\"relay1\":"     + String(relay1.isOn() ? "true" : "false");
  j += ",\"relay2\":"     + String(relay2.isOn() ? "true" : "false");
  j += ",\"mqtt\":"       + jsonTexte(etatMqtt());
  j += ",\"lvlHigh\":"    + (niveauHaut > 0 ? String(niveauHaut, 1) : String("null"));
  j += ",\"lvlLow\":"     + (niveauBas  > 0 ? String(niveauBas, 1)  : String("null"));
  float pct = mesureLevel.valid ? pourcentageCuve(mesureLevel.value) : -1;
  j += ",\"levelPct\":"   + (pct >= 0 ? String(pct, 0) : String("null"));
  j += ",\"tempMin\":"    + (plageTemp.configuree ? String(plageTemp.min, 1) : String("null"));
  j += ",\"tempMax\":"    + (plageTemp.configuree ? String(plageTemp.max, 1) : String("null"));
  j += ",\"ecMin\":"      + (plageEc.configuree ? String(plageEc.min, 0) : String("null"));
  j += ",\"ecMax\":"      + (plageEc.configuree ? String(plageEc.max, 0) : String("null"));
  j += "}";
  return j;
}

// À tous les clients connectés
static void diffuserEtat() {
  if (espConnect.wsClientCount() > 0) espConnect.wsSend(construireEtat());
}

// Diffuse l'état quand la connexion au broker change
static void surveillerMqtt() {
  static ESPConnect::MqttState dernier = ESPConnect::MqttState::Disabled;
  ESPConnect::MqttState etat = espConnect.mqttState();
  if (etat != dernier) {
    dernier = etat;
    diffuserEtat();
  }
}

// ── Pilotage des relais (MQTT et tableau de bord) ─────────────────────────────
static void commanderRelais(uint8_t numero, bool on, const char* source) {
  RelayController& relay = (numero == 1) ? relay1 : relay2;
  Serial.printf("Commande Relay%u (%s) : %s\n", numero, source, on ? "MARCHE" : "ARRÊT");
  on ? relay.turnOn() : relay.turnOff();
  diffuserEtat();
}

// ── Réception MQTT : commandes des relais ─────────────────────────────────────
static bool parseOnOff(const String& payload) {
  return payload == "ON" || payload == "1";
}

void onMqttMessage(const String& topic, const String& payload) {
  if (topic == CONFIG_TOPIC_CMD_RELAY1) {
    commanderRelais(1, parseOnOff(payload), "MQTT");
  } else if (topic == CONFIG_TOPIC_CMD_RELAY2) {
    commanderRelais(2, parseOnOff(payload), "MQTT");
  } else {
    Serial.printf("Topic inconnu : %s\n", topic.c_str());
  }
}

// ── Réception WebSocket : requêtes du tableau de bord ─────────────────────────
// Réponse à une commande de configuration, envoyée au seul client demandeur.
// target : carte concernée sur la page ("level" ou "temp").
static void repondreConfig(uint32_t clientId, const char* target, bool ok, const char* message) {
  espConnect.wsSend(clientId, String("{\"cfgResult\":") + (ok ? "true" : "false") +
                              ",\"cfgTarget\":\"" + target + "\"" +
                              ",\"cfgMessage\":\"" + message + "\"}");
}

// Lit deux nombres "<a>:<b>" ; false si le format est invalide.
static bool lireDeuxValeurs(const String& args, float& a, float& b) {
  int sep = args.indexOf(':');
  if (sep <= 0 || sep == (int)args.length() - 1) return false;
  a = args.substring(0, sep).toFloat();
  b = args.substring(sep + 1).toFloat();
  return true;
}

// "config:<haut>:<bas>" : niveaux de la cuve (cm)
static void traiterConfig(uint32_t clientId, const String& args) {
  float haut, bas;
  if (!lireDeuxValeurs(args, haut, bas)) return repondreConfig(clientId, "level", false, "Format invalide");

  if (haut <= 0 || bas <= 0 || haut > CONFIG_LEVEL_MAX_CM || bas > CONFIG_LEVEL_MAX_CM) {
    return repondreConfig(clientId, "level", false, "Valeurs hors limites (0 à 500 cm)");
  }
  if (bas <= haut) {
    return repondreConfig(clientId, "level", false,
                          "Le niveau bas (cuve vide) doit être une distance plus grande que le niveau haut");
  }
  if (!enregistrerConfigCuve(haut, bas)) {
    return repondreConfig(clientId, "level", false, "Erreur d'écriture en mémoire");
  }
  repondreConfig(clientId, "level", true, "Configuration enregistrée");
  diffuserEtat();
  // Nouveau pourcentage publié sans attendre la prochaine mesure
  if (mesureLevel.valid) publierPourcentage(mesureLevel.value);
}

// "tempcfg:<min>:<max>" / "eccfg:<min>:<max>" : bornes d'une jauge
static void traiterConfigPlage(uint32_t clientId, PlageJauge& pl, const String& args) {
  float vMin, vMax;
  if (!lireDeuxValeurs(args, vMin, vMax)) return repondreConfig(clientId, pl.cible, false, "Format invalide");

  if (vMin < pl.limiteMin || vMax > pl.limiteMax) {
    return repondreConfig(clientId, pl.cible, false, pl.messageLimites);
  }
  if (vMax <= vMin) {
    return repondreConfig(clientId, pl.cible, false, "Le max doit être supérieur au min");
  }
  if (!enregistrerPlage(pl, vMin, vMax)) {
    return repondreConfig(clientId, pl.cible, false, "Erreur d'écriture en mémoire");
  }
  repondreConfig(clientId, pl.cible, true, "Configuration enregistrée");
  diffuserEtat();
}

void onWsMessage(uint32_t clientId, const String& message) {
  if (message.startsWith("config:")) {
    traiterConfig(clientId, message.substring(7));
  } else if (message.startsWith("tempcfg:")) {
    traiterConfigPlage(clientId, plageTemp, message.substring(8));
  } else if (message.startsWith("eccfg:")) {
    traiterConfigPlage(clientId, plageEc, message.substring(6));
  } else if (message == "get") {
    espConnect.wsSend(clientId, construireEtat());
  } else if (message == "relay1:on")  { commanderRelais(1, true,  "Web");
  } else if (message == "relay1:off") { commanderRelais(1, false, "Web");
  } else if (message == "relay2:on")  { commanderRelais(2, true,  "Web");
  } else if (message == "relay2:off") { commanderRelais(2, false, "Web");
  } else {
    Serial.printf("Message WebSocket inconnu : %s\n", message.c_str());
  }
}

// ── Traitement des messages CAN reçus ─────────────────────────────────────────
static void memoriser(Mesure& m, float value, time_t t) {
  m.value    = value;
  m.valid    = true;
  m.received = t;
}

void traiterCanMsg(const CANManager::CANMessage& rxMessage) {
  time_t t = maintenant();

  switch (rxMessage.id) {
    case CONFIG_CAN_ID_waterPresent: {
      bool value = CANManager::decodeBool(rxMessage);
      memoriser(mesurePresent, value ? 1 : 0, t);
      espConnect.publish(CONFIG_TOPIC_waterPresent, value ? "1" : "0");
      Serial.printf("Flux=%s\n", value ? "true" : "false");
      break;
    }

    case CONFIG_CAN_ID_waterTemp: {
      float value = CANManager::decodeFloat(rxMessage);
      memoriser(mesureTemp, value, t);
      espConnect.publish(CONFIG_TOPIC_waterTemp, value);
      Serial.printf("Temp=%.2f°C\n", value);
      break;
    }

    case CONFIG_CAN_ID_waterEc: {
      float value = CANManager::decodeFloat(rxMessage);
      memoriser(mesureEc, value, t);
      espConnect.publish(CONFIG_TOPIC_waterEc, value);
      Serial.printf("EC=%.2fµS/cm\n", value);
      break;
    }

    case CONFIG_CAN_ID_waterLevel: {
      float value = CANManager::decodeFloat(rxMessage);
      memoriser(mesureLevel, value, t);
      espConnect.publish(CONFIG_TOPIC_waterLevel, value);
      Serial.printf("Niveau=%.1fcm\n", value);
      publierPourcentage(value);
      break;
    }

    default:
      Serial.printf("ID CAN inconnu : 0x%03lX\n", (unsigned long)rxMessage.id);
      break;
  }

  lastCanTime = t;
  diffuserEtat();
}

// ── Surveillance de la réception CAN ──────────────────────────────────────────
// Publie une erreur (retenue) sur CONFIG_TOPIC_error quand le capteur se tait
// plus de CONFIG_CAN_TIMEOUT_MS, puis "OK" quand les messages reviennent.
// Si MQTT est déconnecté au moment du changement d'état, la publication est
// retentée à chaque tour de loop jusqu'à ce qu'elle réussisse.
static uint32_t lastCanRxMs     = 0;
static bool     canStatePending = false;

void surveillerCan(bool messageRecu) {
  uint32_t now = millis();

  if (messageRecu) {
    lastCanRxMs = now;
    if (canTimedOut) {
      canTimedOut     = false;
      canStatePending = true;
      Serial.println("[CAN] Réception rétablie");
      diffuserEtat();
    }
  } else if (!canTimedOut && now - lastCanRxMs > CONFIG_CAN_TIMEOUT_MS) {
    canTimedOut     = true;
    canStatePending = true;
    Serial.printf("[CAN] Aucun message depuis %lu s\n",
                  (unsigned long)((now - lastCanRxMs) / 1000));
    diffuserEtat();
  }

  if (canStatePending && espConnect.isMqttConnected()) {
    const char* payload = canTimedOut ? "CAN_TIMEOUT: aucun message du capteur" : "OK";
    if (espConnect.publish(CONFIG_TOPIC_error, payload, true)) {
      canStatePending = false;
    }
  }
}

// ── setup ─────────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(CONFIG_BAUDRATE);
  delay(1000);
  Serial.println("\n[Setup] start");

  // Relais (sortie à l'état sûr au plus tôt)
  relay1.begin();
  relay2.begin();

  // Niveaux haut/bas de la cuve enregistrés
  chargerConfigCuve();
  chargerPlage(plageTemp);
  chargerPlage(plageEc);

  // Bus CAN
  if (!can.begin(CONFIG_PIN_CAN_RX, CONFIG_PIN_CAN_TX, CONFIG_CAN_BAUDRATE)) {
    Serial.println("[Setup] ERREUR : impossible d'initialiser le CAN !");
    while (true) delay(100);
  }

  // Tableau de bord (déclaré avant begin() : prioritaire sur la redirection
  // de "/" vers /status, qui reste accessible)
  espConnect.addRoute("/", HTTP_GET, DASHBOARD_HTML);
  espConnect.onWsMessage(onWsMessage);

  // Wi-Fi + MQTT + OTA (souscriptions renouvelées à chaque reconnexion)
  espConnect.onMqttMessage(onMqttMessage);
  espConnect.subscribe(CONFIG_TOPIC_CMD, 1);
  espConnect.enableOTA(CONFIG_OTA_PASSWORD, CONFIG_OTA_PORT);
  espConnect.begin(CONFIG_DEVICE_NAME, CONFIG_AP_NAME);

  lastCanRxMs = millis();  // le délai de surveillance CAN démarre ici
  Serial.println("[Setup] done");
}

// ── loop ──────────────────────────────────────────────────────────────────────
void loop() {
  // Wi-Fi, MQTT, WebSocket, bouton de réinitialisation et callbacks
  espConnect.loop();
  demarrerNtp();
  surveillerMqtt();

  CANManager::CANMessage rxMessage;
  bool recu = can.receive(rxMessage);
  if (recu) {
    traiterCanMsg(rxMessage);
  }
  surveillerCan(recu);

  // Laisse respirer les autres tâches du cœur 1 (la boucle tournait à 100 %).
  // La file de réception CAN (5 messages) suffit largement à 1 ms près.
  delay(1);
}

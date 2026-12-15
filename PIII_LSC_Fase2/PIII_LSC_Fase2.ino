/*
 * PIII-LSC - Armario Inteligente de Custodia
 * Firmware FASE 2: OLED + Teclado + RFID + Buzzer + Trinco (rele) + WiFi/MQTT
 *
 * O controlo de acesso continua 100% LOCAL: funciona mesmo sem rede.
 * Quando ha rede, os eventos de acesso sao enviados ao servidor (dashboard)
 * e o servidor pode bloquear/desbloquear a caixa.
 *
 * Bibliotecas (Gestor de Bibliotecas do Arduino):
 *   Keypad, MFRC522, Adafruit GFX, Adafruit SSD1306  (ja usadas na fase 1)
 *   MQTT por Joel Gaehwiler (arduino-mqtt)           (nova)
 *
 * Configura WiFi, IP do servidor e DEVICE_ID no ficheiro secrets.h.
 * Abre o Monitor Serie a 115200 para ver os eventos de log.
 */

#include <SPI.h>
#include <Wire.h>
#include <WiFi.h>
#include <MQTT.h>
#include <time.h>
#include <Keypad.h>
#include <MFRC522.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "secrets.h"

// ======================= PINOS =======================
#define PIN_RELE    16   // RX2 -> IN do rele
#define PIN_BUZZER  15   // D15 -> + do buzzer

#define OLED_SDA    23
#define OLED_SCL    22

#define RFID_SS     5
#define RFID_RST    4
#define RFID_SCK    18
#define RFID_MISO   19
#define RFID_MOSI   21

// ===================== CONFIGURACAO =====================
const unsigned long TEMPO_RELE_MS      = 3000;   // quanto tempo o trinco fica aberto
const unsigned long TEMPO_MENSAGEM_MS  = 2000;   // quanto tempo uma mensagem fica no ecra
const unsigned long TIMEOUT_PIN_MS     = 10000;  // apaga o PIN se ninguem carregar em nada
const int           MAX_TENTATIVAS     = 3;      // erros seguidos antes de bloquear
const unsigned long TEMPO_BLOQUEIO_MS  = 30000;  // tempo de bloqueio
const unsigned int  PIN_MAX_DIGITOS    = 8;
const unsigned long INTERVALO_MQTT_MS  = 10000;  // intervalo entre tentativas de ligar ao broker

// ===================== UTILIZADORES =====================
// Por agora ficam aqui no codigo. Mais tarde passam para a memoria
// do ESP32 e sao sincronizados com o servidor (dashboard).
// uid vazio ("") = utilizador so com PIN.
struct Utilizador {
  const char* nome;
  const char* uid;
  const char* pin;
  bool        ativo;   // false = revogado
};

Utilizador utilizadores[] = {
  // nome         UID do cartao    PIN     ativo
  { "Admin",      "81 87 D0 48",   "2525", true  },
  { "Convidado",  "",              "3636", true  },
  { "Antigo",     "",              "9999", false },  // exemplo de revogado
};
const int NUM_UTILIZADORES = sizeof(utilizadores) / sizeof(utilizadores[0]);

// ======================= OLED =======================
Adafruit_SSD1306 display(128, 64, &Wire, -1);
bool oledOk = false;

// ====================== TECLADO ======================
const byte LINHAS = 4;
const byte COLUNAS = 4;
char teclas[LINHAS][COLUNAS] = {
  {'D','C','B','A'},
  {'#','9','6','3'},
  {'0','8','5','2'},
  {'*','7','4','1'}
};
byte pinosLinhas[LINHAS]   = {13, 12, 14, 27};
byte pinosColunas[COLUNAS] = {26, 25, 33, 32};
Keypad teclado = Keypad(makeKeymap(teclas), pinosLinhas, pinosColunas, LINHAS, COLUNAS);

// ======================= RFID =======================
MFRC522 rfid(RFID_SS, RFID_RST);

// ===================== ESTADO =====================
enum Estado { TRANCADO, ABERTO, BLOQUEADO };
Estado estado = TRANCADO;
Estado estadoAntesAbertura = TRANCADO;

unsigned long inicioEstado  = 0;
unsigned long inicioEstadoAntesAbertura = 0;
unsigned long ultimaTecla   = 0;
unsigned long mensagemAte   = 0;   // 0 = nenhuma mensagem temporaria no ecra
String        pinDigitado   = "";
int           tentativasFalhadas = 0;
bool          bloqueioRemoto = false;   // true = bloqueado pelo servidor (sem limite de tempo)

// ===================== REDE / MQTT =====================
WiFiClient net;
MQTTClient client(512);

char topicStatus[48];
char topicAccess[48];
char topicCmd[48];

bool          ntpIniciado       = false;
bool          statusPendente    = true;   // enviar o estado assim que houver ligacao
unsigned long ultimaTentativaMQTT = 0;

// ================ FILA DE EVENTOS (RAM) ================
// Se nao houver rede, os eventos ficam aqui e sao enviados quando voltar.
// O timestamp e calculado no momento do envio a partir do instante do evento,
// por isso funciona mesmo que o relogio (NTP) so fique pronto mais tarde.
struct Evento {
  char          id[37];      // UUID v4 (o servidor ignora duplicados)
  unsigned long ms;          // millis() no momento do evento
  char          user[24];    // "" = desconhecido
  bool          sucesso;
  char          motivo[16];  // "" | wrong_pin | unknown_card | revoked | locked
};
const int FILA_MAX = 30;
Evento fila[FILA_MAX];
int filaInicio = 0;
int filaTam    = 0;

// ================== RELE (TRINCO) ==================
// Ligar = puxar o fio para 0V. Desligar = "largar" o fio.
// (o rele nao desliga com os 3,3V do ESP32, por isso usamos este metodo)
void releLigar() {
  pinMode(PIN_RELE, OUTPUT);
  digitalWrite(PIN_RELE, LOW);
}

void releDesligar() {
  pinMode(PIN_RELE, INPUT);
}

// ======================= ECRA =======================
const char* statusRede() {
  if (WiFi.status() != WL_CONNECTED) return "sem WiFi";
  return client.connected() ? "WiFi + MQTT" : "WiFi, sem MQTT";
}

void tela(const String& linha1, const String& linha2 = "") {
  if (!oledOk) return;
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 10);
  display.println(linha1);
  display.setCursor(0, 30);
  display.println(linha2);
  display.setCursor(0, 54);
  display.print(statusRede());
  display.display();
}

void telaInicial() {
  tela("PIN + * PARA ENTRAR", "OU APROXIME O CARTAO");
}

void mostrarMensagem(const String& linha1, const String& linha2) {
  tela(linha1, linha2);
  mensagemAte = millis() + TEMPO_MENSAGEM_MS;
}

// ====================== BUZZER ======================
void bip(int ms) {
  digitalWrite(PIN_BUZZER, HIGH);
  delay(ms);
  digitalWrite(PIN_BUZZER, LOW);
}

void bipeTecla()   { bip(20); }
void bipeSucesso() { bip(400); }
void bipeErro()    { bip(120); delay(80); bip(120); }

// ==================== LOG DE EVENTOS ====================
// Aparecem no Monitor Serie (alem de irem para o servidor).
void registarEvento(const char* tipo, const char* metodo, const String& detalhe) {
  Serial.printf("[%6lu s] %-16s | %-4s | %s\n",
                millis() / 1000, tipo, metodo, detalhe.c_str());
}

// ==================== ESTADO + FILA ====================
void mudarEstado(Estado novo) {
  if ((estado == ABERTO) != (novo == ABERTO)) statusPendente = true;  // o dashboard mostra o trinco
  estado = novo;
  inicioEstado = millis();
}

void acionarTrinco() {
  if (estado != ABERTO) {
    estadoAntesAbertura = estado;
    inicioEstadoAntesAbertura = inicioEstado;
  }
  releLigar();
  mudarEstado(ABERTO);
}

void gerarUUID(char* out) {
  uint8_t b[16];
  esp_fill_random(b, sizeof(b));
  b[6] = (b[6] & 0x0F) | 0x40;   // versao 4
  b[8] = (b[8] & 0x3F) | 0x80;
  snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
           b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
           b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

void enfileirarAcesso(const char* user, bool sucesso, const char* motivo) {
  if (filaTam == FILA_MAX) {                       // cheia: descarta o mais antigo
    filaInicio = (filaInicio + 1) % FILA_MAX;
    filaTam--;
    Serial.println("AVISO: fila de eventos cheia, o mais antigo foi descartado");
  }
  Evento& e = fila[(filaInicio + filaTam) % FILA_MAX];
  gerarUUID(e.id);
  e.ms = millis();
  strlcpy(e.user, user ? user : "", sizeof(e.user));
  e.sucesso = sucesso;
  strlcpy(e.motivo, motivo ? motivo : "", sizeof(e.motivo));
  filaTam++;
}

// ISO 8601 em UTC. Devolve false se o relogio ainda nao sincronizou.
bool formatarTS(unsigned long msEvento, char* out, size_t tam) {
  time_t agora;
  time(&agora);
  if (agora < 1700000000) return false;            // NTP ainda nao sincronizou
  time_t t = agora - (millis() - msEvento) / 1000;
  struct tm tmUtc;
  gmtime_r(&t, &tmUtc);
  strftime(out, tam, "%Y-%m-%dT%H:%M:%SZ", &tmUtc);
  return true;
}

bool publicarEvento(const Evento& e) {
  char ts[25];
  if (!formatarTS(e.ms, ts, sizeof(ts))) return false;

  String p = String("{\"event_id\":\"") + e.id + "\",\"ts\":\"" + ts + "\",\"user_id\":";
  p += e.user[0] ? String("\"") + e.user + "\"" : String("null");
  p += String(",\"success\":") + (e.sucesso ? "true" : "false");
  if (e.motivo[0]) p += String(",\"reason\":\"") + e.motivo + "\"";
  p += "}";
  return client.publish(topicAccess, p, false, 1);   // QoS 1
}

bool publicarStatus() {
  char p[64];
  snprintf(p, sizeof(p), "{\"online\":true,\"door_open\":%s}", estado == ABERTO ? "true" : "false");
  return client.publish(topicStatus, p, true, 1);    // retained
}

// ================== PROCURAR UTILIZADOR ==================
int procurarPorUID(const String& uid) {
  for (int i = 0; i < NUM_UTILIZADORES; i++) {
    if (strlen(utilizadores[i].uid) > 0 && uid == utilizadores[i].uid) return i;
  }
  return -1;
}

int procurarPorPIN(const String& pin) {
  for (int i = 0; i < NUM_UTILIZADORES; i++) {
    if (pin == utilizadores[i].pin) return i;
  }
  return -1;
}

// ================== ACESSO ==================
void concederAcesso(const Utilizador& u, const char* metodo) {
  tentativasFalhadas = 0;
  registarEvento("ABERTURA", metodo, u.nome);
  enfileirarAcesso(u.nome, true, "");
  tela("ACESSO LIBERADO", String("Ola, ") + u.nome);
  bipeSucesso();
  acionarTrinco();
}

// motivo: wrong_pin | unknown_card | revoked
void recusarAcesso(const char* metodo, const String& detalhe, const String& linha2,
                   const char* motivo, const char* user = nullptr) {
  tentativasFalhadas++;
  registarEvento("ACESSO_RECUSADO", metodo, detalhe);
  enfileirarAcesso(user, false, motivo);
  bipeErro();

  if (tentativasFalhadas >= MAX_TENTATIVAS) {
    bloqueioRemoto = false;
    mudarEstado(BLOQUEADO);
    mensagemAte = 0;
    enfileirarAcesso(nullptr, false, "locked");     // avisa o servidor do bloqueio
    Serial.printf("           >> Bloqueado %lu s apos %d tentativas falhadas\n",
                  TEMPO_BLOQUEIO_MS / 1000, MAX_TENTATIVAS);
  } else {
    mostrarMensagem("ACESSO NEGADO", linha2);
  }
}

// ============ COMANDOS DO SERVIDOR (dashboard) ============
void bloquearRemoto() {
  releDesligar();
  pinDigitado = "";
  mensagemAte = 0;
  bloqueioRemoto = true;
  mudarEstado(BLOQUEADO);
  registarEvento("BLOQUEIO_REMOTO", "MQTT", "pedido pelo servidor");
}

void desbloquearRemoto() {
  bloqueioRemoto = false;
  if (estado == ABERTO && estadoAntesAbertura == BLOQUEADO) {
    tentativasFalhadas = 0;
    estadoAntesAbertura = TRANCADO;
  }
  if (estado == BLOQUEADO) {
    tentativasFalhadas = 0;
    mudarEstado(TRANCADO);
    telaInicial();
  }
  registarEvento("DESBLOQUEIO_REMOTO", "MQTT", "pedido pelo servidor");
}

void abrirRemoto() {
  pinDigitado = "";
  mensagemAte = 0;
  registarEvento("ABERTURA_REMOTA", "MQTT", "pedido pelo servidor");
  tela("ABERTURA REMOTA", "TRINCO LIBERADO");
  acionarTrinco();
}

void mensagemMQTT(String &topic, String &payload) {
  Serial.println("MQTT [" + topic + "] " + payload);
  if (payload.indexOf("\"lock\"") >= 0)        bloquearRemoto();
  else if (payload.indexOf("\"unlock\"") >= 0) desbloquearRemoto();
  else if (payload.indexOf("\"open\"") >= 0)   abrirRemoto();
}

// ==================== TECLADO ====================
void verificarPIN() {
  int i = procurarPorPIN(pinDigitado);
  pinDigitado = "";

  if (i < 0) {
    recusarAcesso("PIN", "PIN invalido", "PIN ERRADO", "wrong_pin");
  } else if (!utilizadores[i].ativo) {
    recusarAcesso("PIN", String(utilizadores[i].nome) + " (revogado)", "UTILIZADOR REVOGADO",
                  "revoked", utilizadores[i].nome);
  } else {
    concederAcesso(utilizadores[i], "PIN");
  }
}

void tratarTeclado() {
  char tecla = teclado.getKey();
  if (!tecla) return;

  bipeTecla();
  ultimaTecla = millis();
  mensagemAte = 0;

  // CONFIRMAR: * (ou A, ou #)
  if (tecla == '*' || tecla == 'A' || tecla == '#') {
    if (pinDigitado.length() > 0) verificarPIN();
    return;
  }

  // LIMPAR: C
  if (tecla == 'C') {
    pinDigitado = "";
    telaInicial();
    return;
  }

  if (tecla >= '0' && tecla <= '9') {    // digito
    if (pinDigitado.length() < PIN_MAX_DIGITOS) pinDigitado += tecla;
    String asteriscos = "";
    for (unsigned int i = 0; i < pinDigitado.length(); i++) asteriscos += "*";
    tela("PIN:", asteriscos);
  }
  // Teclas B e D: reservadas para mais tarde (ex.: codigo OTP)
}

// ===================== RFID =====================
String lerUID() {
  String uid = "";
  for (byte i = 0; i < rfid.uid.size; i++) {
    if (rfid.uid.uidByte[i] < 0x10) uid += "0";
    uid += String(rfid.uid.uidByte[i], HEX);
    if (i < rfid.uid.size - 1) uid += " ";
  }
  uid.toUpperCase();
  return uid;
}

void tratarRFID() {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) return;

  String uid = lerUID();
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();

  Serial.println("           Cartao lido: " + uid);
  pinDigitado = "";
  mensagemAte = 0;

  int i = procurarPorUID(uid);
  if (i < 0) {
    recusarAcesso("RFID", "UID nao registado: " + uid, uid, "unknown_card");
  } else if (!utilizadores[i].ativo) {
    recusarAcesso("RFID", String(utilizadores[i].nome) + " (revogado)", "CARTAO REVOGADO",
                  "revoked", utilizadores[i].nome);
  } else {
    concederAcesso(utilizadores[i], "RFID");
  }
}

// ===================== REDE =====================
void tratarRede() {
  // NTP: arranca uma vez quando o WiFi liga (o ESP32 mantem a sincronizacao sozinho)
  if (!ntpIniciado && WiFi.status() == WL_CONNECTED) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");   // UTC
    ntpIniciado = true;
    Serial.println("WiFi ligado, IP " + WiFi.localIP().toString());
  }

  client.loop();

  // (re)liga ao broker sem bloquear o teclado mais do que o necessario
  if (WiFi.status() == WL_CONNECTED && !client.connected() &&
      (ultimaTentativaMQTT == 0 || millis() - ultimaTentativaMQTT >= INTERVALO_MQTT_MS)) {
    ultimaTentativaMQTT = millis();
    client.setWill(topicStatus, "{\"online\":false,\"door_open\":false}", true, 1);  // LWT
    bool ok = (strlen(MQTT_USER) > 0) ? client.connect(DEVICE_ID, MQTT_USER, MQTT_PASS)
                                      : client.connect(DEVICE_ID);
    if (ok) {
      client.subscribe(topicCmd, 1);
      statusPendente = true;
      Serial.println("MQTT ligado");
    } else {
      Serial.println("MQTT: falha ao ligar ao broker");
    }
  }

  if (!client.connected()) return;

  // um envio por volta do loop, para o teclado/RFID continuarem fluidos
  if (statusPendente) {
    if (publicarStatus()) statusPendente = false;
  } else if (filaTam > 0) {
    if (publicarEvento(fila[filaInicio])) {
      filaInicio = (filaInicio + 1) % FILA_MAX;
      filaTam--;
    }
  }
}

// ====================== SETUP ======================
void setup() {
  releDesligar();                        // primeiro de tudo: trinco desligado

  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("===== PIII-LSC | Firmware fase 2 =====");

  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);

  Wire.begin(OLED_SDA, OLED_SCL);
  oledOk = display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  if (!oledOk) Serial.println("AVISO: OLED nao encontrado (o resto continua a funcionar)");

  SPI.begin(RFID_SCK, RFID_MISO, RFID_MOSI, RFID_SS);
  rfid.PCD_Init();
  byte versao = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  if (versao == 0x00 || versao == 0xFF) {
    Serial.println("AVISO: leitor RFID nao responde (verifica os fios)");
  } else {
    Serial.printf("RFID OK (versao 0x%02X)\n", versao);
  }

  // Rede (nao bloqueia: o acesso local funciona mesmo sem WiFi)
  snprintf(topicStatus, sizeof(topicStatus), "atm/%s/status", DEVICE_ID);
  snprintf(topicAccess, sizeof(topicAccess), "atm/%s/events/access", DEVICE_ID);
  snprintf(topicCmd,    sizeof(topicCmd),    "atm/%s/cmd", DEVICE_ID);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  client.begin(MQTT_HOST, MQTT_PORT, net);
  client.setOptions(30, true, 1000);     // keepalive 30 s, clean session, timeout 1 s
  client.onMessage(mensagemMQTT);

  tela("PIII-LSC", "A INICIAR...");
  bip(100);
  delay(1000);

  Serial.printf("%d utilizadores carregados\n", NUM_UTILIZADORES);
  Serial.println("Pronto. Eventos:");
  Serial.println("[ tempo  ] EVENTO           | VIA  | DETALHE");
  telaInicial();
}

// ====================== LOOP ======================
void loop() {
  tratarRede();

  switch (estado) {

    case ABERTO:
      // trinco aberto durante TEMPO_RELE_MS, depois tranca sozinho
      if (millis() - inicioEstado >= TEMPO_RELE_MS) {
        releDesligar();
        Estado retorno = estadoAntesAbertura;
        if (retorno == BLOQUEADO && !bloqueioRemoto &&
            millis() - inicioEstadoAntesAbertura >= TEMPO_BLOQUEIO_MS) {
          tentativasFalhadas = 0;
          retorno = TRANCADO;
        }
        mudarEstado(retorno);
        if (retorno == BLOQUEADO && !bloqueioRemoto) {
          inicioEstado = inicioEstadoAntesAbertura;  // mantém o tempo restante do bloqueio local
        }
        if (retorno == TRANCADO) {
          telaInicial();
        } else if (bloqueioRemoto) {
          tela("BLOQUEADO", "PELO SERVIDOR");
        } else {
          unsigned long passou = millis() - inicioEstado;
          unsigned long faltam = (TEMPO_BLOQUEIO_MS - passou) / 1000 + 1;
          tela("BLOQUEADO", "Aguarde " + String(faltam) + " s");
        }
      }
      break;

    case BLOQUEADO: {
      teclado.getKey();                  // ignora teclas durante o bloqueio
      unsigned long passou = millis() - inicioEstado;
      if (!bloqueioRemoto && passou >= TEMPO_BLOQUEIO_MS) {
        tentativasFalhadas = 0;
        mudarEstado(TRANCADO);
        telaInicial();
      } else {
        static unsigned long ultimaAtualizacao = 0;
        if (millis() - ultimaAtualizacao >= 500) {
          ultimaAtualizacao = millis();
          if (bloqueioRemoto) {
            tela("BLOQUEADO", "PELO SERVIDOR");
          } else {
            unsigned long faltam = (TEMPO_BLOQUEIO_MS - passou) / 1000 + 1;
            tela("BLOQUEADO", "Aguarde " + String(faltam) + " s");
          }
        }
      }
      break;
    }

    case TRANCADO: {
      tratarTeclado();
      tratarRFID();

      // apaga mensagens temporarias (ex.: ACESSO NEGADO)
      if (mensagemAte != 0 && (long)(millis() - mensagemAte) >= 0) {
        mensagemAte = 0;
        telaInicial();
      }

      // apaga o PIN a meio se ninguem carregar em nada
      if (pinDigitado.length() > 0 && millis() - ultimaTecla >= TIMEOUT_PIN_MS) {
        pinDigitado = "";
        telaInicial();
      }

      // atualiza a linha de estado da rede no ecra inicial
      static const char* ultimaRede = "";
      const char* rede = statusRede();
      if (rede != ultimaRede) {
        ultimaRede = rede;
        if (pinDigitado.length() == 0 && mensagemAte == 0) telaInicial();
      }
      break;
    }
  }

  delay(5);   // da folga ao WiFi/MQTT
}

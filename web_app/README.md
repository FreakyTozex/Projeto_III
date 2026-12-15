# Caixa inteligente de custódia — arquitetura do sistema

## 1. Objetivo e âmbito

O projeto implementa uma caixa de custódia cujo acesso é controlado por um ESP32. O dispositivo pode funcionar localmente, com teclado matricial e cartão RFID, e comunica por MQTT com uma aplicação web para apresentar o estado, consultar o histórico e enviar comandos remotos.

O protótipo dispõe de teclado 4×4, leitor RFID MFRC522, ecrã OLED SSD1306, buzzer e relé para o trinco. Não tem sensor de porta, piezoelétrico, célula de carga ou outro sensor de peso. Consequentemente, o sistema regista tentativas de acesso e comandos, mas não deteta depósitos, levantamentos, abertura física da porta ou violação.

O controlo de credenciais no ESP32 é local. Os PINs, UIDs e utilizadores usados pelo firmware permanecem definidos no dispositivo; a página de cartões guarda hashes no servidor, mas ainda não sincroniza essa lista com o ESP32.

## 2. Arquitetura geral

O MQTT liga o dispositivo ao back-end. O browser comunica com o Nginx por HTTP e WebSocket; o Nginx encaminha os pedidos da API para o FastAPI e serve os ficheiros estáticos do React.

```mermaid
flowchart LR
    Browser[Browser · React]
    Nginx[Nginx · ficheiros estáticos e proxy]
    API[FastAPI · API REST e WebSocket]
    DB[(PostgreSQL)]
    MQTT[Mosquitto · broker MQTT]
    ESP[ESP32 · teclado, RFID, OLED, buzzer e relé]

    Browser -->|HTTP /api| Nginx
    Browser <-->|WebSocket /ws| Nginx
    Nginx -->|proxy| API
    Nginx -->|serve aplicação| Browser
    API <--> DB
    ESP -->|eventos e estado| MQTT
    MQTT -->|eventos e estado| API
    API -->|comandos| MQTT
    MQTT -->|lock, unlock, open| ESP
```

### Componentes

| Componente | Responsabilidade |
|---|---|
| ESP32 | Valida PIN e UID localmente, controla o estado de acesso, atualiza OLED e buzzer, aciona o relé e comunica por MQTT. |
| Mosquitto | Recebe o estado e os eventos do ESP32 e entrega comandos publicados pelo back-end. |
| FastAPI | Expõe endpoints REST, consome e publica mensagens MQTT, valida payloads e coordena a persistência e as atualizações em direto. |
| PostgreSQL | Guarda eventos de auditoria, estado conhecido dos dispositivos e hashes de cartões. |
| React | Apresenta dispositivos, estado do trinco, indicadores, atividade e gestão de cartões. Envia comandos à API. |
| Nginx | Serve a aplicação React compilada e encaminha `/api`, `/docs` e `/ws` para o back-end. |
| Simulador | Imita um dispositivo MQTT para desenvolvimento sem hardware físico. |

O serviço `frontend` do Docker Compose é apenas um compilador: produz os ficheiros React num volume partilhado e termina com código de saída zero. É o Nginx que serve a página.

## 3. Funcionamento do controlo de acesso

O ESP32 mantém a decisão de acesso local, sem depender da disponibilidade da webapp ou da rede:

1. Um utilizador introduz um PIN e confirma no teclado, ou aproxima um cartão RFID.
2. O firmware compara a credencial com os utilizadores ativos definidos localmente.
3. Se a credencial for válida, o ESP32 ativa o relé e entra no estado `ABERTO` durante 3 segundos. No fim do intervalo, desativa o relé e volta ao estado anterior de acesso; normalmente, `TRANCADO`.
4. Se a credencial for inválida, o ESP32 regista uma recusa. Ao atingir três falhas consecutivas, entra em `BLOQUEADO` durante 30 segundos.
5. O servidor pode aplicar um bloqueio remoto sem limite de tempo. O comando `unlock` remove bloqueios, mas não aciona o relé.

O comando remoto `open` ativa o relé pelo mesmo intervalo de 3 segundos. Não apaga o bloqueio existente: quando o intervalo termina, o ESP32 regressa ao estado de bloqueio anterior, se ainda se aplicar.

Como não existe sensor de porta, `door_open` representa **o trinco eletricamente liberado pelo relé**, e não uma medição da posição da porta.

## 4. Comunicação MQTT

O identificador do dispositivo é usado nos tópicos MQTT. Um dispositivo com ID `atm-01` publica, por exemplo, em `atm/atm-01/status`. As mensagens do ESP32 e os comandos usam QoS 1. Eventos de acesso não são retained; o estado é retained para que um novo subscritor receba o último valor conhecido.

### 4.1 ESP32 → servidor: eventos de acesso

**Tópico:** `atm/{DEVICE_ID}/events/access`

**QoS:** 1 · **Retained:** não

Cada evento tem um UUID único e timestamp ISO 8601 em UTC. Em caso de repetição do mesmo evento, o back-end evita inserir novamente o `event_id`.

Exemplo de acesso autorizado:

```json
{
  "event_id": "550e8400-e29b-41d4-a716-446655440000",
  "ts": "2026-12-15T14:32:10Z",
  "user_id": "Admin",
  "success": true
}
```

Exemplo de acesso recusado:

```json
{
  "event_id": "7d444840-9dc0-11d1-b245-5ffdce74fad2",
  "ts": "2026-12-15T14:33:10Z",
  "user_id": null,
  "success": false,
  "reason": "wrong_pin"
}
```

Os motivos definidos são `wrong_pin`, `unknown_card`, `revoked` e `locked`. `locked` é um evento adicional emitido quando se atinge o limite de tentativas. O firmware mantém uma fila de 30 eventos em RAM quando não consegue publicar; ao encher, descarta o evento mais antigo. A fila não sobrevive a um reinício.

### 4.2 ESP32 → servidor: estado

**Tópico:** `atm/{DEVICE_ID}/status`

**QoS:** 1 · **Retained:** sim

```json
{
  "online": true,
  "door_open": false
}
```

O ESP32 publica o estado ao ligar e quando o relé abre ou fecha. O *Last Will and Testament* (LWT), também retained e QoS 1, publica `{"online":false,"door_open":false}` se a ligação MQTT cair sem encerramento normal.

O esquema do back-end aceita opcionalmente um campo `locked`, mas o firmware atual não o inclui no payload. Assim, o campo `locked` apresentado pela aplicação é atualizado pelos comandos remotos `lock` e `unlock`; não confirma o estado de bloqueio local após três falhas.

### 4.3 Servidor → ESP32: comandos

**Tópico:** `atm/{DEVICE_ID}/cmd`

**QoS:** 1 · **Retained:** não

| Payload | Efeito no ESP32 |
|---|---|
| `{"action":"open"}` | Ativa o relé por 3 segundos. Depois restaura o estado de bloqueio anterior. |
| `{"action":"lock"}` | Bloqueia o acesso local sem limite de tempo e desativa o relé. |
| `{"action":"unlock"}` | Remove o bloqueio remoto ou por tentativas; não abre o trinco. |

O endpoint valida que o dispositivo existe e está online antes de publicar o comando. O registo de auditoria confirma que o pedido foi aceite e publicado pelo servidor, não que o ESP32 o executou. A aplicação observa o estado do relé através da mensagem `status` seguinte; ainda não existe uma mensagem MQTT de confirmação de comando.

## 5. Fluxos entre a aplicação e o dispositivo

### Atualização do painel

1. O ESP32 publica um evento de acesso ou um estado no Mosquitto.
2. O consumidor MQTT do FastAPI valida o tópico e o JSON com modelos Pydantic.
3. O back-end grava o evento ou atualiza o dispositivo no PostgreSQL.
4. O back-end difunde uma mensagem pelo WebSocket `/ws`.
5. O React atualiza a cache e o painel sem recarregar a página.

### Abertura remota

1. O utilizador carrega em **Abrir trinco (3 s)** no painel.
2. O React envia `POST /api/devices/{id}/cmd` com `{"action":"open"}`.
3. O FastAPI verifica se o dispositivo está registado e online, publica `atm/{id}/cmd` por MQTT e grava um evento `command`.
4. O ESP32 recebe `open`, ativa o relé e publica o estado com `door_open: true`.
5. Após 3 segundos, o ESP32 desativa o relé, restaura o estado de bloqueio aplicável e publica `door_open: false`.

O servidor não comunica por HTTP diretamente com o ESP32. O caminho de controlo é **React → HTTP → FastAPI → MQTT → ESP32**.

## 6. API e interface

O Nginx expõe a API sob `/api` e a documentação automática do FastAPI em `/docs`.

| Endpoint | Utilização |
|---|---|
| `POST /api/auth/login` | Valida credenciais e cria uma sessão em cookie HttpOnly. |
| `GET /api/auth/me` | Devolve o utilizador e o perfil da sessão atual. |
| `POST /api/auth/logout` | Termina a sessão no browser. |
| `GET /api/events?limit=100` | Lista eventos de acesso e comandos. |
| `GET /api/devices` | Lista estado e última comunicação dos dispositivos. |
| `GET /api/stats/daily?days=14` | Calcula acessos autorizados, recusas e bloqueios por dia. |
| `POST /api/devices/{id}/cmd` | Publica `open` para ambos os perfis; `lock` e `unlock` só para `admin`. |
| `GET /api/cards` | Lista cartões registados no servidor (só `admin`). |
| `POST /api/cards` | Regista um nome e um hash de UID (só `admin`). |
| `DELETE /api/cards/{id}` | Remove um cartão do servidor (só `admin`). |
| `WS /ws` | Entrega eventos e estados atualizados ao painel. |

Na página de cartões, o browser calcula SHA-256 do UID normalizado (hexadecimal maiúsculo, sem separadores) antes de enviar o registo. O UID em claro não é enviado para o servidor. Esta lista ainda não é sincronizada com a tabela local do firmware.

### Autenticação e perfis

Existem dois perfis configurados no `.env`, sem criação pública de contas:

| Perfil | Permissões na aplicação |
|---|---|
| `admin` | Consulta o painel e o histórico, gere cartões e pode enviar `open`, `lock` e `unlock`. |
| `user` | Consulta o painel, histórico e estatísticas, e pode enviar `open`. Não acede à página nem aos endpoints de cartões, nem pode enviar `lock` ou `unlock`. |

O back-end valida permissões em cada endpoint; ocultar a página de cartões e os controlos de bloqueio no React é apenas uma adaptação da interface. O WebSocket entrega estado e eventos a ambos os perfis. A sessão usa um cookie assinado, HttpOnly, SameSite Strict e com validade configurável. O servidor guarda as credenciais de acesso no ambiente de execução, não na tabela de cartões.

Configura `AUTH_SECRET_KEY`, `AUTH_ADMIN_USERNAME`, `AUTH_ADMIN_PASSWORD`, `AUTH_USER_USERNAME` e `AUTH_USER_PASSWORD` no `.env`. A chave deve ter pelo menos 32 caracteres e ser aleatória; por exemplo, pode ser gerada com `python -c "import secrets; print(secrets.token_urlsafe(48))"`. Define `AUTH_COOKIE_SECURE=true` quando a aplicação for servida por HTTPS; mantém `false` apenas em desenvolvimento por HTTP.

## 7. Persistência e modelo de dados

O PostgreSQL contém três entidades principais:

- **`events`**: auditoria imutável de acessos e comandos. `event_id` é único para deduplicação de publicações QoS 1. Eventos de acesso incluem utilizador, sucesso e motivo; eventos de comando guardam a ação `open`, `lock` ou `unlock`.
- **`devices`**: estado conhecido por dispositivo, incluindo `online`, `door_open`, `locked` e `last_seen`.
- **`cards`**: nome, hash do UID e estado ativo do cartão registado no servidor.

Os dados da base de dados são mantidos no volume Docker `pg_data`. A persistência do Mosquitto usa o volume `mosquitto_data`. O estado e a fila temporária de eventos do ESP32 permanecem na RAM do microcontrolador.

Na inicialização, o back-end cria tabelas em falta e aplica alterações simples e idempotentes. O projeto ainda não utiliza Alembic para gerir versões do esquema.

## 8. Execução local

Requisitos: Docker e Docker Compose.

```bash
cp .env.example .env
# Define pelo menos uma POSTGRES_PASSWORD adequada no .env
docker compose up -d --build
```

- Dashboard: `http://localhost/` ou `http://IP-DO-SERVIDOR/`
- Documentação da API: `http://localhost/docs`
- Broker MQTT para o ESP32: `IP-DO-SERVIDOR:1883`
- Logs do back-end: `docker compose logs -f backend`
- Simulador opcional: `docker compose --profile sim up -d simulator`

O frontend é compilado durante a construção da imagem e copiado para o volume que o Nginx monta como conteúdo estático. Por isso, o contentor `frontend` termina normalmente com o estado `Exited (0)`; o contentor que permanece a servir a página é o `nginx`.

## 9. Segurança, limitações e trabalho futuro

- As páginas e operações da webapp requerem sessão e o back-end aplica permissões por perfil. Como `open` aciona fisicamente o trinco, usa palavras-passe fortes, define `AUTH_SECRET_KEY` e mantém a aplicação numa rede de confiança.
- O Mosquitto continua configurado para aceitar ligações anónimas em desenvolvimento. As permissões `admin`/`user` protegem a API web; não impedem um cliente com acesso direto à porta MQTT 1883 de publicar comandos. Para uma instalação protegida faltam utilizadores por dispositivo, ACLs por tópico e TLS ou restrição de rede.
- O back-end não recebe confirmação explícita de execução dos comandos. O evento registado representa o pedido publicado; uma evolução possível é adicionar um tópico de resposta/ack do dispositivo.
- O estado `locked` não é enviado pelo firmware atual; a indicação no dashboard não representa necessariamente bloqueios locais temporários.
- A gestão de cartões no browser ainda não sincroniza credenciais com o ESP32. PINs, UIDs e utilizadores continuam locais ao firmware.
- A fila de eventos é volátil e perde-se se o ESP32 reiniciar antes de publicar. Pode ser movida para NVS.
- Não existem sensores para detetar posição da porta, peso, depósitos, levantamentos ou violação.
- As alterações ao esquema são aplicadas sem histórico de migrações; recomenda-se migrar para Alembic antes de evoluir a base de dados.

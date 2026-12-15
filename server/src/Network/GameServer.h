#ifndef F4MPSERVER_GAMESERVER_H
#define F4MPSERVER_GAMESERVER_H

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include <queue>
#include <mutex>
#include <chrono>

#include <steam/steamnetworkingsockets.h>
#include <steam/isteamnetworkingsockets.h>
#include <steam/isteamnetworkingutils.h>

enum class MessageType : uint16_t {
    Invalid = 0,
    ConnectionRequest = 1,
    ConnectionAccepted = 2,
    ConnectionRejected = 3,
    Disconnect = 4,
    PlayerPosition = 10,
    PlayerRotation = 11,
    PlayerAnimation = 12,
    PlayerAppearance = 13,
    PlayerEquipment = 14,   // armas/ropa puestas (Fase 3)
    WorldState = 15,        // el host difunde hora y clima
    PlayerAction = 16,      // accion puntual de un jugador: disparo, recarga...
    NpcDamage = 17,         // un cliente (no host) hirio a un NPC: el host aplica el danio
    PlayerDamage = 18,      // un NPC hirio al cuerpo de un jugador en otra maquina
    WorldItem = 19,         // un jugador cogio un objeto del mundo o movio cosas de un contenedor
    ChatMessage = 20,
    QuestStage = 21,        // el host difunde la etapa de una mision
    DoorState = 22,         // un jugador abrio/cerro (o abrio la cerradura de) una puerta
    DamageDealt = 30,
    EntitySpawn = 40,
    EntityState = 41,
    NpcState = 50,      // el host difunde el estado de un NPC; el servidor lo reenvia
};

#pragma pack(push, 1)

struct MessageHeader {
    MessageType type;
    uint32_t size;
    uint64_t timestamp;
};

struct ConnectionRequestMsg {
    char playerName[64];
    uint32_t protocolVersion;
};

struct ConnectionAcceptedMsg {
    uint32_t playerId;
    uint32_t currentPlayers;
    uint32_t maxPlayers;
};

// Se envia (tipo Disconnect) cuando un jugador se va o es expulsado, para que
// los demas clientes eliminen su cuerpo AL INSTANTE (sin esperar al timeout).
struct PlayerLeftMsg {
    uint32_t playerId;
};

struct PlayerPositionMsg {
    uint32_t playerId;
    float x, y, z;
    float velocityX, velocityY, velocityZ;
    float angleZ;        // heading de vista
    float speed;         // velocidad de movimiento
    float moveDir;       // direccion del movimiento relativa al facing
    uint32_t cellId;
    bool isMoving;
    bool isRunning;
    bool isSprinting;
    bool isSneaking;
    bool isJumping;
    bool weaponDrawn;   // arma/magia en mano (debe coincidir con la del cliente)
};

struct PlayerAppearanceMsg {
    uint32_t playerId;
    uint32_t raceFormID;
    uint32_t hairColor;
    int32_t  sex;
    uint8_t  skinR, skinG, skinB, skinA;
    uint8_t  numHeadParts;
    uint8_t  _pad[3];
    uint32_t headParts[16];
};

// Equipo del jugador (Fase 3): FormIDs de las armas y ropa que lleva PUESTAS.
// Son formularios "base" (TESObjectARMO / TESObjectWEAP), que coinciden entre maquinas
// si todos tienen los mismos mods. Se reenvia cuando cambia y cada 3 s (asi tambien le
// llega a quien se conecte tarde).
struct PlayerEquipmentMsg {
    uint32_t playerId;
    uint8_t  count;          // cuantas entradas de items[] son validas
    uint8_t  _pad[3];
    uint32_t items[32];      // ropa/armadura y armas secundarias (p. ej. granadas)
    // ARMA PRINCIPAL aparte, con sus MODIFICACIONES (OMODs): en Fallout 4 una misma arma
    // base cambia muchisimo segun sus piezas (canon, culata, mira...). Sin los mods, el
    // otro PC veria la version "de fabrica" (por eso salia un arma distinta).
    uint32_t weaponId;       // FormID del arma en la mano (0 = punos)
    uint8_t  numMods;
    uint8_t  _pad2[3];
    struct WeaponMod { uint32_t modId; uint8_t index; uint8_t rank; uint8_t _pad[2]; } mods[24];
};

// Estado del mundo que difunde el HOST cada segundo: hora y clima. Los demas clientes
// ajustan su juego para ver el mismo cielo.
struct WorldStateMsg {
    float    gameHour;        // 0..24 (variable global GameHour)
    float    gameDaysPassed;  // dias transcurridos (GameDaysPassed)
    uint32_t weatherFormId;   // TESWeather actual del host (0 = ninguno)
};

// Accion PUNTUAL de un jugador (no es un estado continuo como la posicion): disparar,
// recargar... Se manda en el momento en que ocurre.
enum class PlayerActionType : uint8_t { Fire = 1, Reload = 2 };
struct PlayerActionMsg {
    uint32_t playerId;
    uint8_t  action;         // PlayerActionType
    uint8_t  _pad[3];
};

struct ChatMessageMsg {
    uint32_t senderId;
    char message[256];
    uint8_t channel;
};

// Estado de un NPC difundido por el host (debe coincidir con la del cliente). El
// servidor solo la REENVIA a los demas; no interpreta su contenido.
struct NpcStateMsg {
    uint32_t formId;
    float x, y, z;
    float angleZ;
    float speed;
    bool isMoving;
    bool isSneaking;
    bool isDead;
    float health;
    uint8_t weaponDrawn;
    uint8_t gun;
    uint8_t inCombat;
    uint8_t _pad;
    uint32_t baseId;
};

// Danio que un cliente (no host) hizo a un NPC. El servidor solo lo reenvia: el host
// es quien lo aplica (debe coincidir con la del cliente).
struct NpcDamageMsg {
    uint32_t formId;
    float amount;
};

// Un NPC hirio al CUERPO de un jugador en la maquina de otro (normalmente el host,
// que es donde los NPCs tienen IA y atacan). El servidor se lo reenvia SOLO al
// jugador herido, que se quita esa vida a si mismo.
struct PlayerDamageMsg {
    uint32_t targetId;   // id del jugador herido
    float amount;        // vida que pierde
};

// Cambio de objetos que hizo un jugador y que los demas deben copiar:
//  kind 1 = cogio del suelo el objeto del mundo refId -> los demas lo ocultan (Disable).
//  kind 2 = saco (count < 0) o metio (count > 0) baseId en el contenedor refId
//           (cofre, cadaver...) -> los demas hacen lo mismo en SU copia del contenedor.
// Etapa de una mision en el juego del HOST. Las misiones son del host: los demas
// avanzan su copia de la mision hasta esa etapa (SetStage).
struct QuestStageMsg {
    uint32_t questId;        // FormID de la mision
    uint16_t stage;          // etapa actual en el host
    uint16_t _pad;
};

// Estado de una puerta tras usarla un jugador. Los demas ponen su copia igual.
struct DoorStateMsg {
    uint32_t doorId;         // FormID de la puerta
    uint8_t  open;           // 1 = abierta
    uint8_t  locked;         // 1 = cerrada con llave
    uint8_t  _pad[2];
};

enum class WorldItemKind : uint8_t { PickUp = 1, Container = 2, Drop = 3 };
struct WorldItemMsg {
    uint32_t playerId;
    uint8_t  kind;           // WorldItemKind
    uint8_t  _pad[3];
    uint32_t refId;          // objeto del mundo (kind 1) o contenedor (kind 2)
    uint32_t baseId;         // objeto base (que es: un rifle, una lata...)
    int32_t  count;          // cuantos (kind 2: negativo = sacados; kind 3: el stack tirado)
    float    x, y, z;        // kind 3: donde cayo el objeto
    float    angX, angY, angZ;  // kind 3: rotacion con la que cayo
    uint32_t originId;       // kind 1 de un objeto SOLTADO: jugador que lo solto (0 = objeto fijo del mundo)
};

struct DamageDealtMsg {
    uint32_t attackerId;
    uint32_t targetId;
    uint64_t targetFormId;
    float damageAmount;
    uint8_t damageType;
    bool isCritical;
};

#pragma pack(pop)

constexpr uint32_t PROTOCOL_VERSION = 1;
constexpr uint16_t DEFAULT_SERVER_PORT = 7779;
constexpr uint32_t MAX_PLAYERS = 64;

struct ClientInfo {
    uint32_t id;
    HSteamNetConnection connection;
    std::string name;
    float x, y, z;
    float yaw, pitch, roll;
    uint32_t cellId;
    bool isConnected;
    double lastUpdate;
    bool hasAppearance = false;
    PlayerAppearanceMsg appearance{};
};

class GameServer {
public:
    static GameServer& GetInstance();

    bool Initialize(uint16_t port = DEFAULT_SERVER_PORT);
    void Shutdown();

    void Run();
    void Update();

    bool IsRunning() const { return m_running; }
    uint32_t GetPlayerCount() const;

    void SetMaxPlayers(uint32_t n) { if (n > 0) m_maxPlayers = n; }
    void SetName(const std::string& name) { m_name = name; }
    void SetMaster(const std::string& url) { m_master = url; }
    void SetTickRate(int r) { if (r >= 1 && r <= 256) m_tickRate = r; }
    void Stop() { m_running = false; }

    // Encola un comando de consola para procesarlo en el hilo principal.
    void QueueCommand(const std::string& cmd);

private:
    GameServer() = default;

    // --- Consola de administracion ---
    void ProcessConsoleCommands();
    void HandleCommand(const std::string& line);
    void CmdList();
    void CmdKick(uint32_t id);
    void CmdSay(const std::string& msg);
    void PrintStatus();
    double UptimeSeconds() const;

    void HandleConnectionRequest(HSteamNetConnection conn, const ConnectionRequestMsg* msg);
    void HandlePlayerPosition(HSteamNetConnection conn, const PlayerPositionMsg* msg);
    void HandleNpcState(HSteamNetConnection conn, const NpcStateMsg* msg);
    void HandlePlayerAppearance(HSteamNetConnection conn, const PlayerAppearanceMsg* msg);
    void HandlePlayerEquipment(HSteamNetConnection conn, const PlayerEquipmentMsg* msg);
    void HandleWorldState(HSteamNetConnection conn, const WorldStateMsg* msg);
    void HandlePlayerAction(HSteamNetConnection conn, const PlayerActionMsg* msg);
    void HandleNpcDamage(HSteamNetConnection conn, const NpcDamageMsg* msg);
    void HandlePlayerDamage(HSteamNetConnection conn, const PlayerDamageMsg* msg);
    void HandleWorldItem(HSteamNetConnection conn, const WorldItemMsg* msg);
    void HandleQuestStage(HSteamNetConnection conn, const QuestStageMsg* msg);
    void HandleDoorState(HSteamNetConnection conn, const DoorStateMsg* msg);
    void HandleChatMessage(HSteamNetConnection conn, const ChatMessageMsg* msg);

    void BroadcastMessage(MessageType type, const void* data, uint32_t size, uint32_t excludeId = 0);
    void SendMessageToClient(uint32_t clientId, MessageType type, const void* data, uint32_t size);

    void ProcessMessages();

    // Callback global de GNS -> instancia singleton.
    static void OnConnStatusChangedStatic(SteamNetConnectionStatusChangedCallback_t* info);
    void OnConnStatusChanged(SteamNetConnectionStatusChangedCallback_t* info);

    ISteamNetworkingSockets* m_sockets = nullptr;
    HSteamListenSocket m_listenSocket = k_HSteamListenSocket_Invalid;
    HSteamNetPollGroup m_pollGroup = k_HSteamNetPollGroup_Invalid;

    std::unordered_map<HSteamNetConnection, ClientInfo> m_clients;
    std::mutex m_clientsMutex;

    uint32_t m_nextClientId = 1;
    uint32_t m_maxPlayers = MAX_PLAYERS;
    uint16_t m_port = DEFAULT_SERVER_PORT;
    int m_tickRate = 60;   // ticks/s (configurable con "tick-rate")
    std::string m_name = "F4MP Server";
    std::string m_master;  // URL del master server (vacio = desactivado)

    std::chrono::steady_clock::time_point m_startTime;
    std::chrono::steady_clock::time_point m_lastStatus;

    std::queue<std::string> m_commands;
    std::mutex m_cmdMutex;

    bool m_running = false;
    bool m_initialized = false;
};

#endif

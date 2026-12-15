#ifndef F4MPCLIENT_NETWORKCLIENT_H
#define F4MPCLIENT_NETWORKCLIENT_H

#include <cstdint>
#include <string>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <chrono>
#include <vector>

#include <steam/steamnetworkingsockets.h>
#include <steam/isteamnetworkingsockets.h>
#include <steam/isteamnetworkingutils.h>

namespace Network {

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
    NpcState = 50,      // el host difunde el estado de un NPC (por FormID)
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

// (tipo Disconnect) el servidor la envia cuando un jugador se va o es expulsado,
// para eliminar su cuerpo AL INSTANTE sin esperar al timeout de 5 s.
struct PlayerLeftMsg {
    uint32_t playerId;
};

struct PlayerPositionMsg {
    uint32_t playerId;
    float x, y, z;
    float velocityX, velocityY, velocityZ;
    float angleZ;        // heading de vista (rad): hacia donde mira el jugador
    float speed;         // velocidad de movimiento (unidades/seg)
    float moveDir;       // direccion del movimiento relativa al facing (rad, 0 = adelante)
    uint32_t cellId;
    bool isMoving;
    bool isRunning;
    bool isSprinting;
    bool isSneaking;
    bool isJumping;
    bool weaponDrawn;   // arma/magia en mano (postura de combate)
};

// Apariencia del jugador (Fase 2A): se envia una vez al conectar y se reparte.
struct PlayerAppearanceMsg {
    uint32_t playerId;
    uint32_t raceFormID;
    uint32_t hairColor;      // RGBA empaquetado (BGSColorForm::color)
    int32_t  sex;            // 0 male, 1 female, -1 none
    uint8_t  skinR, skinG, skinB, skinA;  // bodyTintColor del NPC
    uint8_t  numHeadParts;
    uint8_t  _pad[3];
    uint32_t headParts[16];  // formIDs de head parts (pelo, ojos, barba, cejas...)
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

// Estado de un NPC que difunde el HOST. El FormID identifica al mismo NPC en las dos
// maquinas (para NPCs "fijos" del mundo, el FormID coincide). El cliente busca su NPC
// local por ese FormID y lo conduce a este estado.
struct NpcStateMsg {
    uint32_t formId;     // FormID del NPC (identidad comun entre maquinas)
    float x, y, z;
    float angleZ;        // heading
    float speed;         // para animacion (mas adelante)
    bool isMoving;
    bool isSneaking;
    bool isDead;         // el host lo tiene muerto
    float health;        // vida ACTUAL del NPC en el host (actor value "Health")
    uint8_t weaponDrawn; // 1 = lleva el arma desenfundada
    uint8_t gun;         // 0 = nada, 1 = disparando, 2 = recargando (como PlayerActionType)
    uint8_t inCombat;    // 1 = esta en combate en el host
    uint8_t _pad;
    uint32_t baseId;     // objeto BASE del NPC (que NPC es). Para los creados en partida
                         // (formId >= 0xFF000000) el cliente crea uno de esta base.
};

// Un cliente que NO es host hirio a un NPC. Como el host manda sobre los NPCs, el
// cliente no se queda con ese danio: se lo pide al host, que lo aplica a SU copia del
// NPC y luego difunde la vida nueva (NpcStateMsg.health) a todos.
struct NpcDamageMsg {
    uint32_t formId;     // FormID del NPC herido
    float amount;        // puntos de vida que perdio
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
//  kind 3 = solto count x baseId al suelo en pos/ang -> los demas crean el objeto ahi
//           (el ref que crea el juego al soltar es temporal, distinto en cada maquina).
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

#pragma pack(pop)

constexpr uint32_t PROTOCOL_VERSION = 1;
constexpr uint16_t DEFAULT_SERVER_PORT = 7779;

class NetworkClient {
public:
    static NetworkClient& GetInstance();

    bool Initialize();
    void Shutdown();

    bool Connect(const std::string& address, uint16_t port = DEFAULT_SERVER_PORT);
    void Disconnect();

    bool IsConnected() const { return m_connected; }

    void SetPlayerName(const std::string& name) { m_playerName = name; }

    void SendPacket(MessageType type, const void* data, uint32_t size);

    // Llamar periodicamente: procesa callbacks de GNS y mensajes entrantes.
    void PumpMessages();

    uint32_t GetPlayerId() const { return m_playerId; }

    // Copia del estado de los jugadores remotos (id -> ultima posicion).
    std::unordered_map<uint32_t, PlayerPositionMsg> GetRemotePlayers();

    // Apariencia recibida de un jugador remoto. Devuelve false si aun no llego.
    bool GetAppearance(uint32_t playerId, PlayerAppearanceMsg& out);

    // Equipo recibido de un jugador remoto. Devuelve false si aun no llego.
    bool GetEquipment(uint32_t playerId, PlayerEquipmentMsg& out);

    // Ultimo estado del mundo recibido del host. false si no hay (o lleva >5 s sin llegar).
    bool GetWorldState(WorldStateMsg& out);

    // Acciones puntuales recibidas (disparos, recargas) desde la ultima llamada. Las
    // devuelve y vacia la cola: cada accion se procesa UNA sola vez.
    std::vector<PlayerActionMsg> PopActions();

    // Danios a NPCs que mandaron otros clientes (solo el host los aplica). Igual que
    // PopActions: devuelve la cola y la vacia.
    std::vector<NpcDamageMsg> PopNpcDamage();

    // Vida total que me han quitado los NPCs en otras maquinas desde la ultima llamada.
    float PopPlayerDamage();

    // Objetos cogidos / contenedores cambiados por otros jugadores (cola, se vacia).
    std::vector<WorldItemMsg> PopWorldItems();

    // Etapas de mision recibidas del host (cola, se vacia).
    std::vector<QuestStageMsg> PopQuestStages();

    // Puertas cambiadas por otros jugadores (cola, se vacia).
    std::vector<DoorStateMsg> PopDoors();

    // Copia de los NPCs difundidos por el host (formId -> ultimo estado).
    std::unordered_map<uint32_t, NpcStateMsg> GetRemoteNpcs();

private:
    NetworkClient() = default;

    static void OnConnStatusChangedStatic(SteamNetConnectionStatusChangedCallback_t* info);
    void OnConnStatusChanged(SteamNetConnectionStatusChangedCallback_t* info);
    void SendConnectionRequest();

    ISteamNetworkingSockets* m_sockets = nullptr;
    ISteamNetworkingUtils* m_utils = nullptr;

    HSteamNetConnection m_connection = k_HSteamNetConnection_Invalid;

    bool m_connected = false;
    bool m_initialized = false;
    uint32_t m_playerId = 0;
    std::string m_playerName = "Wastelander";

    std::mutex m_mutex;

    // Jugadores remotos (actualizado desde PumpMessages).
    std::mutex m_remoteMutex;
    std::unordered_map<uint32_t, PlayerPositionMsg> m_remotePlayers;
    std::unordered_map<uint32_t, std::chrono::steady_clock::time_point> m_remoteLastSeen;
    std::unordered_map<uint32_t, PlayerAppearanceMsg> m_remoteAppearance;
    std::unordered_map<uint32_t, PlayerEquipmentMsg> m_remoteEquipment;
    std::vector<PlayerActionMsg> m_actions;   // cola de acciones pendientes
    std::vector<NpcDamageMsg> m_npcDamage;    // cola de danios a NPCs pendientes
    float m_playerDamage = 0.0f;              // danio a MI jugador pendiente de aplicar
    std::vector<WorldItemMsg> m_worldItems;   // cambios de objetos pendientes de aplicar
    std::vector<QuestStageMsg> m_questStages; // etapas de mision pendientes de aplicar
    std::vector<DoorStateMsg> m_doors;        // puertas pendientes de aplicar
    WorldStateMsg m_worldState{};
    std::chrono::steady_clock::time_point m_worldStateTime{};
    bool m_hasWorldState = false;

    // NPCs difundidos por el host (formId -> estado) + cuando se vio cada uno.
    std::unordered_map<uint32_t, NpcStateMsg> m_remoteNpcs;
    std::unordered_map<uint32_t, std::chrono::steady_clock::time_point> m_npcLastSeen;
};

}

#endif

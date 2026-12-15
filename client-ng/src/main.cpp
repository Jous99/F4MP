#include "pch.h"
#include "F4SEMenuFramework.h"
#include "network/NetworkClient.h"

#include <thread>
#include <chrono>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// HITO 2 + 3: menu in-game (F4SE Menu Framework) + red real.
// El menu conecta/desconecta y un hilo de red envia tu posicion al servidor.

namespace F4MP
{
    static char g_serverAddr[64] = "127.0.0.1";
    static int  g_serverPort = 7779;
    static char g_playerName[64] = "Wastelander";
    static std::atomic<bool> g_netThreadStarted{ false };

    // Si soy HOST, difundo el estado de los NPCs cercanos. Si no, los recibo y conduzco
    // los NPCs locales (por FormID) al estado que manda el host. (Toggle desde el menu.)
    static bool g_isHost = false;

    // Host dedicado INVISIBLE: si esta activo, NO envio mi propia posicion, asi que a los
    // demas no se les spawnea un cuerpo para mi (mi Fallout solo hace de "mundo" que
    // difunde NPCs). Mi personaje sigue existiendo en mi juego para cargar la zona.
    static bool g_hideSelf = false;

    static void BodiesSync();       // declaracion adelantada (se define mas abajo)
    static void BroadcastNpcs();    // host: difundir NPCs cercanos
    static void NpcsSync();         // cliente: conducir NPCs locales por FormID

    // "Health" es un ActorValue (como Fuerza o Carisma). Para leerlo o cambiarlo el juego
    // pide su ActorValueInfo, que sacamos de la tabla global. nullptr si aun no esta lista.
    static const RE::ActorValueInfo* HealthAV()
    {
        auto* avs = RE::ActorValue::GetSingleton();
        return avs ? avs->health : nullptr;
    }

    // Pone la vida ACTUAL de un actor a un valor exacto. El juego no tiene "SetHealth":
    // la vida actual = maxima - "danio acumulado". Asi que para subirla restauramos
    // (RestoreActorValue) y para bajarla anadimos danio (ModActorValue con kDamage).
    static void SetHealth(RE::Actor* actor, const RE::ActorValueInfo& hp, float valor)
    {
        const float actual = actor->GetActorValue(hp);
        const float diff = valor - actual;
        if (diff > 0.01f)       actor->RestoreActorValue(hp, diff);
        else if (diff < -0.01f) actor->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, hp, diff);
    }

    // Captura la apariencia del jugador local (Fase 2A) para enviarla al servidor.
    static Network::PlayerAppearanceMsg CaptureAppearance(uint32_t myId)
    {
        Network::PlayerAppearanceMsg a{};
        a.playerId = myId;
        a.sex = -1;
        auto* pl = RE::PlayerCharacter::GetSingleton();
        if (!pl) return a;
        a.sex = static_cast<int32_t>(pl->GetSex());
        if (pl->race) a.raceFormID = pl->race->GetFormID();

        auto* npc = pl->GetNPC();
        if (npc) {
            a.skinR = static_cast<uint8_t>(npc->bodyTintColorR);
            a.skinG = static_cast<uint8_t>(npc->bodyTintColorG);
            a.skinB = static_cast<uint8_t>(npc->bodyTintColorB);
            a.skinA = static_cast<uint8_t>(npc->bodyTintColorA);
            if (npc->headRelatedData && npc->headRelatedData->hairColor)
                a.hairColor = npc->headRelatedData->hairColor->color;

            auto hp = npc->GetHeadParts();
            uint8_t n = static_cast<uint8_t>(std::min<size_t>(hp.size(), 16));
            a.numHeadParts = n;
            for (uint8_t i = 0; i < n; ++i)
                a.headParts[i] = hp[i] ? hp[i]->GetFormID() : 0;
        }
        return a;
    }

    // ================= EQUIPO (Fase 3): armas y ropa =================
    // Lista las armas y piezas de ropa/armadura que el jugador lleva PUESTAS. Recorremos
    // su inventario (inventoryList) y, de cada objeto, miramos si alguna de sus "pilas"
    // (stacks) esta equipada. Solo mandamos el FormID base del objeto.
    static Network::PlayerEquipmentMsg CaptureEquipment(uint32_t myId)
    {
        Network::PlayerEquipmentMsg e{};
        e.playerId = myId;
        auto* pl = RE::PlayerCharacter::GetSingleton();
        if (!pl || !pl->inventoryList) return e;
        // Cual es el arma PRINCIPAL? La que esta en el indice de equipo 0 (el 2 son las
        // granadas, por ejemplo). Lo sacamos de la lista de objetos equipados del proceso.
        RE::TESForm* armaPrincipal = nullptr;
        if (pl->currentProcess && pl->currentProcess->middleHigh) {
            auto* mh = pl->currentProcess->middleHigh;
            mh->equippedItemsLock.lock();
            for (auto& eqi : mh->equippedItems) {
                if (eqi.equipIndex.index == 0 && eqi.item.object && eqi.item.object->Is(RE::ENUM_FORM_ID::kWEAP)) {
                    armaPrincipal = eqi.item.object;
                    break;
                }
            }
            mh->equippedItemsLock.unlock();
        }

        auto* inv = pl->inventoryList;
        inv->rwLock.lock_read();               // el juego tambien toca el inventario: candado de lectura
        for (auto& item : inv->data) {
            auto* obj = item.object;
            if (!obj || !(obj->Is(RE::ENUM_FORM_ID::kARMO) || obj->Is(RE::ENUM_FORM_ID::kWEAP)))
                continue;                      // solo ropa/armadura y armas
            if (obj->GetFormID() >= 0xFF000000)
                continue;                      // objeto creado en partida: su ID no existe en el otro PC
            for (auto* st = item.stackData.get(); st; st = st->nextStack.get()) {
                if (!st->IsEquipped()) continue;
                if (obj == armaPrincipal && e.weaponId == 0) {
                    // Arma principal: guardamos su ID y la lista de mods de ESTA pila.
                    e.weaponId = obj->GetFormID();
                    auto* ie = st->extra ? st->extra->GetByType<RE::BGSObjectInstanceExtra>() : nullptr;
                    if (ie && ie->values) {
                        for (const auto& d : ie->GetIndexData()) {
                            if (d.disabled || e.numMods >= std::size(e.mods)) continue;
                            e.mods[e.numMods++] = { d.objectID, d.index, d.rank, { 0, 0 } };
                        }
                    }
                } else if (e.count < std::size(e.items)) {
                    e.items[e.count++] = obj->GetFormID();
                }
                break;
            }
        }
        inv->rwLock.unlock_read();
        return e;
    }

    // Hilo principal: manda el equipo si ha cambiado, y si no, cada 3 s igualmente (por si
    // alguien se conecto tarde o se perdio un paquete).
    static void SendEquipmentIfChanged()
    {
        auto& net = Network::NetworkClient::GetInstance();
        if (!net.IsConnected() || g_hideSelf) return;
        static Network::PlayerEquipmentMsg s_last{};
        static std::chrono::steady_clock::time_point s_lastSend{};
        auto eq = CaptureEquipment(net.GetPlayerId());
        std::sort(eq.items, eq.items + eq.count);   // ordenado: asi comparar es facil
        const auto ahora = std::chrono::steady_clock::now();
        const bool cambio = eq.count != s_last.count ||
                            !std::equal(eq.items, eq.items + eq.count, s_last.items) ||
                            eq.weaponId != s_last.weaponId || eq.numMods != s_last.numMods ||
                            std::memcmp(eq.mods, s_last.mods, sizeof(eq.mods)) != 0;
        if (cambio || std::chrono::duration<float>(ahora - s_lastSend).count() > 3.0f) {
            net.SendPacket(Network::MessageType::PlayerEquipment, &eq, sizeof(eq));
            if (cambio) REX::INFO("[F4MP] equipo enviado: {} objeto(s), arma {:#x} con {} mod(s)",
                eq.count, eq.weaponId, eq.numMods);
            s_last = eq;
            s_lastSend = ahora;
        }
    }

    // ================= MUNDO: hora y clima (host autoritativo) =================
    // HOST: manda su hora y su clima.
    // ================= MISIONES (host autoritativo) =================
    // El juego no nos da un evento facil de "cambio de etapa", asi que el host REVISA sus
    // misiones una vez por segundo y manda las que han cambiado de etapa desde la ultima
    // vez. Cada 15 s las manda TODAS otra vez, para que un jugador que acaba de entrar
    // se ponga al dia. Solo misiones "de verdad" (principal, facciones, secundarias, DLC):
    // las de tipo "ninguno" son misiones internas del juego (IA, escenas...) y no hay que
    // tocarlas.
    static std::unordered_map<uint32_t, uint16_t> g_questSent;   // host: questId -> etapa ya enviada

    static void BroadcastQuests()
    {
        auto& net = Network::NetworkClient::GetInstance();
        if (!net.IsConnected() || !g_isHost) { g_questSent.clear(); return; }
        (void)net.PopQuestStages();          // soy host: las de otros no me mandan
        static int s_tick = 0;
        const bool todas = (++s_tick % 15) == 0;
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh) return;
        for (auto* q : dh->GetFormArray<RE::TESQuest>()) {
            if (!q || q->data.questType == 0 || q->currentStage == 0) continue;
            const uint32_t id = q->GetFormID();
            if (id >= 0xFF000000) continue;
            auto it = g_questSent.find(id);
            if (!todas && it != g_questSent.end() && it->second == q->currentStage) continue;
            if (it == g_questSent.end() || it->second != q->currentStage)
                REX::INFO("[F4MP] mision {:#x} -> etapa {} (la mando)", id, q->currentStage);
            g_questSent[id] = q->currentStage;
            Network::QuestStageMsg m{};
            m.questId = id;
            m.stage = q->currentStage;
            net.SendPacket(Network::MessageType::QuestStage, &m, sizeof(m));
        }
    }

    // CLIENTE: avanza mis misiones hasta la etapa del host. Solo hacia DELANTE: si yo ya
    // voy por una etapa igual o mayor no la toco (volver atras rompe los scripts).
    static void ApplyQuests()
    {
        auto& net = Network::NetworkClient::GetInstance();
        for (const auto& m : net.PopQuestStages()) {
            auto* f = RE::TESForm::GetFormByID(m.questId);
            auto* q = f ? f->As<RE::TESQuest>() : nullptr;
            if (!q || q->currentStage >= m.stage) continue;
            // SetStage hace lo mismo que el comando de consola "setstage": ejecuta el
            // script de esa etapa (dialogos, objetos, marcadores...) como si la hubieras
            // alcanzado tu.
            const uint16_t antes = q->currentStage;
            const bool ok = q->SetStage(m.stage);
            REX::INFO("[F4MP] mision {:#x}: etapa {} -> {} ({})", m.questId, antes, m.stage, ok ? "ok" : "rechazada");
        }
    }

    static void BroadcastWorldState()
    {
        auto& net = Network::NetworkClient::GetInstance();
        if (!net.IsConnected() || !g_isHost) return;
        auto* cal = RE::Calendar::GetSingleton();
        auto* sky = RE::Sky::GetSingleton();
        if (!cal || !cal->gameHour || !cal->gameDaysPassed) return;
        Network::WorldStateMsg w{};
        w.gameHour = cal->gameHour->GetValue();
        w.gameDaysPassed = cal->gameDaysPassed->GetValue();
        w.weatherFormId = (sky && sky->currentWeather) ? sky->currentWeather->GetFormID() : 0;
        net.SendPacket(Network::MessageType::WorldState, &w, sizeof(w));
    }

    // CLIENTE: pone su hora y su clima como los del host.
    static void ApplyWorldState()
    {
        static bool s_forzado = false;          // hemos forzado un clima?
        static uint32_t s_climaForzado = 0;
        auto& net = Network::NetworkClient::GetInstance();
        Network::WorldStateMsg w{};
        auto* sky = RE::Sky::GetSingleton();
        if (g_isHost || !net.IsConnected() || !net.GetWorldState(w)) {
            // No hay host mandando: devolver el clima a la normalidad (si lo habiamos tocado).
            if (s_forzado && sky) { sky->ResetWeather(); s_forzado = false; s_climaForzado = 0;
                REX::INFO("[F4MP] mundo: sin host, clima normal otra vez"); }
            return;
        }
        auto* cal = RE::Calendar::GetSingleton();
        if (cal && cal->gameHour && cal->gameDaysPassed) {
            // Hora: solo corregimos si la diferencia es > 0,05 h (3 minutos de juego). Cada
            // juego avanza su reloj por su cuenta, asi que pequenas diferencias son normales
            // y corregirlas cada segundo haria "saltar" las sombras.
            float diff = std::fabs(cal->gameHour->value - w.gameHour);
            if (diff > 12.0f) diff = 24.0f - diff;    // 23:59 vs 00:01 = 2 minutos, no 24 h
            if (diff > 0.05f) {
                cal->gameHour->value = w.gameHour;
                cal->gameDaysPassed->value = w.gameDaysPassed;
            }
        }
        // Clima: si el del host es distinto, lo forzamos (una vez por cambio).
        if (sky && w.weatherFormId && w.weatherFormId != s_climaForzado) {
            auto* f = RE::TESForm::GetFormByID(w.weatherFormId);
            auto* weather = f ? f->As<RE::TESWeather>() : nullptr;
            if (weather) {
                sky->ForceWeather(weather, true);
                s_forzado = true;
                s_climaForzado = w.weatherFormId;
                REX::INFO("[F4MP] mundo: clima del host {:#x} aplicado", w.weatherFormId);
            }
        }
    }

    // ---- Hilo de red: procesa mensajes, envia la posicion y sincroniza cuerpos ----
    static void NetThread()
    {
        using namespace std::chrono;
        auto lastSend = steady_clock::now();
        auto lastSync = steady_clock::now();

        for (;;) {
            auto& net = Network::NetworkClient::GetInstance();
            net.PumpMessages();

            static bool s_sentAppearance = false;
            if (net.IsConnected()) {
                auto now = steady_clock::now();

                // Enviar nuestra apariencia UNA vez al conectar (Fase 2A).
                if (!s_sentAppearance) {
                    F4SE::GetTaskInterface()->AddTask([]() {
                        auto& net2 = Network::NetworkClient::GetInstance();
                        if (!net2.IsConnected()) return;
                        auto ap = CaptureAppearance(net2.GetPlayerId());
                        net2.SendPacket(Network::MessageType::PlayerAppearance, &ap, sizeof(ap));
                        REX::INFO("[F4MP] apariencia enviada (sexo={} raza={:#x} headparts={})",
                            ap.sex, ap.raceFormID, ap.numHeadParts);
                    });
                    s_sentAppearance = true;
                }

                // Si soy host dedicado invisible, no envio mi jugador (no aparezco).
                if (!g_hideSelf && duration_cast<milliseconds>(now - lastSend).count() >= 16) {  // 60/s
                    static RE::NiPoint3 s_lastPos{};
                    static bool s_havePos = false;
                    static auto s_lastPosTime = now;
                    const float sendDt = std::chrono::duration<float>(now - s_lastPosTime).count();
                    s_lastPosTime = now;

                    if (auto* player = RE::PlayerCharacter::GetSingleton()) {
                        const auto pos = player->GetPosition();
                        const float facing = player->GetEyeHeading();

                        // Velocidad y direccion a partir del desplazamiento real.
                        float speed = 0.0f, moveDir = 0.0f;
                        if (s_havePos && sendDt > 0.0001f && sendDt < 1.0f) {
                            float dx = pos.x - s_lastPos.x, dy = pos.y - s_lastPos.y;
                            float horizDist = std::sqrt(dx * dx + dy * dy);
                            speed = horizDist / sendDt;
                            if (horizDist > 1.0f) moveDir = std::atan2(dx, dy) - facing;  // 0 = adelante
                        }
                        s_lastPos = pos;
                        s_havePos = true;

                        Network::PlayerPositionMsg msg{};
                        msg.playerId = net.GetPlayerId();
                        msg.x = pos.x;
                        msg.y = pos.y;
                        msg.z = pos.z;
                        msg.angleZ = facing;  // hacia donde miras (cursor/camara)
                        msg.speed = speed;
                        msg.moveDir = moveDir;
                        msg.isMoving = speed > 10.0f;
                        msg.isSprinting = speed > 300.0f;   // umbral aprox. de sprint
                        msg.isRunning = speed > 150.0f && !msg.isSprinting;
                        msg.isSneaking = player->IsSneaking();
                        msg.isJumping = player->IsJumping();              // en el aire / saltando
                        msg.weaponDrawn = player->GetWeaponMagicDrawn();  // arma en mano?
                        msg.cellId = 0;
                        lastSend = now;
                        net.SendPacket(Network::MessageType::PlayerPosition, &msg, sizeof(msg));

                        // ---- DISPAROS y RECARGAS ----
                        // gunState dice que esta haciendo el arma: kFire = disparando,
                        // kReloading = recargando... Mandamos una accion al ENTRAR en esos
                        // estados. Con armas automaticas el estado se queda en kFire mientras
                        // mantienes el gatillo, asi que repetimos el disparo cada 120 ms.
                        static RE::GUN_STATE s_lastGun = RE::GUN_STATE::kRelaxed;
                        static auto s_lastFire = now;
                        const RE::GUN_STATE gun = player->gunState;
                        const bool disparando = gun == RE::GUN_STATE::kFire || gun == RE::GUN_STATE::kFireSighted;
                        const bool antesDisp = s_lastGun == RE::GUN_STATE::kFire || s_lastGun == RE::GUN_STATE::kFireSighted;
                        Network::PlayerActionMsg act{};
                        act.playerId = net.GetPlayerId();
                        if (disparando && (!antesDisp || duration_cast<milliseconds>(now - s_lastFire).count() >= 120)) {
                            act.action = static_cast<uint8_t>(Network::PlayerActionType::Fire);
                            net.SendPacket(Network::MessageType::PlayerAction, &act, sizeof(act));
                            s_lastFire = now;
                        }
                        if (gun == RE::GUN_STATE::kReloading && s_lastGun != RE::GUN_STATE::kReloading) {
                            act.action = static_cast<uint8_t>(Network::PlayerActionType::Reload);
                            net.SendPacket(Network::MessageType::PlayerAction, &act, sizeof(act));
                        }
                        s_lastGun = gun;
                    } else {
                        lastSend = now;
                    }
                }
                // Sincronizar cuerpos en el hilo PRINCIPAL ~60/s (para interpolar suave).
                if (duration_cast<milliseconds>(now - lastSync).count() >= 16) {
                    lastSync = now;
                    F4SE::GetTaskInterface()->AddTask([]() { BodiesSync(); });
                }

                // Mundo (hora y clima): 1 vez por segundo basta, cambian despacio.
                static auto lastWorld = now;
                if (duration_cast<milliseconds>(now - lastWorld).count() >= 1000) {
                    lastWorld = now;
                    F4SE::GetTaskInterface()->AddTask([]() {
                        if (g_isHost) { BroadcastWorldState(); BroadcastQuests(); }
                        else { ApplyWorldState(); ApplyQuests(); g_questSent.clear(); }
                    });
                }

                // Equipo: comprobar 2 veces por segundo si ha cambiado (leer el inventario
                // es mas caro que la posicion, y la ropa no cambia tan a menudo).
                static auto lastEquip = now;
                if (duration_cast<milliseconds>(now - lastEquip).count() >= 500) {
                    lastEquip = now;
                    F4SE::GetTaskInterface()->AddTask([]() { SendEquipmentIfChanged(); });
                }

                // NPCs (host autoritativo): si soy host, difundo los NPCs cercanos ~20/s;
                // si no, conduzco mis NPCs locales al estado recibido ~60/s.
                // Por que estos numeros: con 10 envios/s el NPC llegaba a su objetivo y se
                // quedaba parado esperando el siguiente paquete (se veia "a saltitos").
                // 20/s da el doble de muestras, y conducir a 60/s (como los cuerpos de
                // jugador) reparte el movimiento en pasos mas pequenos.
                static auto lastNpcSend = now;
                static auto lastNpcSync = now;
                if (g_isHost) {
                    if (duration_cast<milliseconds>(now - lastNpcSend).count() >= 50) {
                        lastNpcSend = now;
                        F4SE::GetTaskInterface()->AddTask([]() { BroadcastNpcs(); });
                    }
                } else {
                    if (duration_cast<milliseconds>(now - lastNpcSync).count() >= 16) {
                        lastNpcSync = now;
                        F4SE::GetTaskInterface()->AddTask([]() { NpcsSync(); });
                    }
                }
            } else {
                s_sentAppearance = false;  // al reconectar, reenviar la apariencia
            }

            std::this_thread::sleep_for(milliseconds(8));
        }
    }

    // ---- PRUEBA de spawn: coloca un Protectron en tu posicion via Papyrus ----
    // Llama a ObjectReference.PlaceAtMe por la VM (independiente de version, sin
    // direcciones fijas). Es solo para comprobar que spawnear funciona.
    // 0x00000007 = base del jugador (lleva tu apariencia). placeatme 7 => copia de tu personaje.
    // (Antes 0x00106B09 = Protectron de prueba.)
    static const uint32_t kDummyBase = 0x00000007;

    // Busca un actor de la base indicada cerca del jugador que NO este ya reclamado.
    static RE::Actor* FindNearbyActor(uint32_t baseFormId, const std::unordered_set<uint32_t>& exclude)
    {
        auto* pl = RE::PlayerCharacter::GetSingleton();
        if (!pl) return nullptr;
        auto* cell = pl->GetParentCell();
        if (!cell) return nullptr;
        const RE::NiPoint3 pos = pl->GetPosition();

        RE::Actor* found = nullptr;
        cell->ForEachReferenceInRange(pos, 800.0f, [&](RE::TESObjectREFR* ref) {
            if (ref && ref != static_cast<RE::TESObjectREFR*>(pl)) {
                auto* base = ref->GetObjectReference();
                if (base && base->GetFormID() == baseFormId && exclude.find(ref->GetFormID()) == exclude.end()) {
                    found = ref->As<RE::Actor>();
                    return RE::BSContainer::ForEachResult::kStop;
                }
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });
        return found;
    }

    // ================= Cuerpos de jugadores remotos (Fase A) =================
    static std::unordered_map<uint32_t, uint32_t> g_bodies;      // playerId -> formID del actor
    static std::unordered_map<uint32_t, float> g_lastHeading;    // playerId -> ultimo heading aplicado

    // Ultimo estado de movimiento aplicado a cada cuerpo. Sirve para disparar los
    // eventos del grafo (moveStart/moveStop, SprintStart/SprintStop) SOLO cuando el
    // estado cambia, en vez de cada tick (si no, el grafo no avanzaria nunca).
    struct BodyAnimState { bool moving = false; bool sprinting = false; bool init = false;
                           bool weaponDrawn = false; bool jumping = false; bool sneaking = false;
                           float smoothSpeed = 0.0f; float aimX = 0.0f; float aimY = 0.0f;
                           // --- agacharse (anti-parpadeo) ---
                           bool sneakRx = false;      // ultimo valor recibido por red
                           std::chrono::steady_clock::time_point sneakRxSince{};  // desde cuando no cambia
                           std::chrono::steady_clock::time_point lastSneakFix{};  // ultima re-afirmacion
                           int sneakFixes = 0;        // re-afirmaciones en el ultimo segundo (log)
                           // --- salto ---
                           std::chrono::steady_clock::time_point jumpSince{};     // cuando despego
                           bool jumpTimedOut = false; // forzamos aterrizaje por tiempo (no re-despegar)
                         };
    static std::unordered_map<uint32_t, BodyAnimState> g_animState;
    static bool g_lastOkSpeed = false, g_lastOkDir = false;       // retorno de SetGraphVariable (debug)
    static bool g_graphDumped = false;                            // ya volcamos las variables del grafo?

    // Diagnostico: lista que variables del grafo de animacion EXISTEN en el cuerpo.
    // Asi dejamos de adivinar nombres y usamos los reales.
    static void DumpGraphVars(RE::Actor* actor)
    {
        static const char* kFloats[] = {
            "Speed", "Direction", "SpeedSampled", "TurnDelta", "Turn", "MovementSpeed",
            "SpeedRatio", "PitchDelta", "LeftRight", "ForwardBack", "walkSpeed",
            "vertVelocity", "AnimSpeed", "fMovementDirection", "MoveSpeed"
        };
        static const char* kBools[] = {
            "IsMoving", "bMoving", "IsSprinting", "bSprinting", "bIsSprinting", "IsSneaking",
            "IsRunning", "bIsMovementDriven", "bAnimationDriven", "IsNPC", "bWantToSprint",
            "IsSynced", "bIsSynced", "GraphControlsMovement", "IsFirstPerson", "bAllowRotation",
            // candidatos de SALTO / AIRE / AGACHARSE (para descubrir el nombre real):
            "bInJumpState", "IsJumping", "bIsJumping", "IsInAir", "bInAir", "IsFalling",
            "bIsSneaking", "IsSneaky", "IsCrouching", "bSneaking"
        };
        REX::INFO("[F4MP] ===== VOLCADO variables del grafo (existen) =====");
        for (auto* n : kFloats) {
            float o = 0.0f;
            if (actor->GetGraphVariableImplFloat(n, o))
                REX::INFO("[F4MP]   FLOAT {} = {:.3f}", n, o);
        }
        for (auto* n : kBools) {
            bool o = false;
            if (actor->GetGraphVariableImplBool(n, o))
                REX::INFO("[F4MP]   BOOL  {} = {}", n, o);
        }
        REX::INFO("[F4MP] ===== fin del volcado =====");
    }
    static bool g_spawnPending = false;
    static uint32_t g_spawnFor = 0;
    static std::chrono::steady_clock::time_point g_spawnAt;

    static std::unordered_set<uint32_t> ClaimedFormIds()
    {
        std::unordered_set<uint32_t> s;
        for (auto& [pid, fid] : g_bodies) s.insert(fid);
        return s;
    }

    // Cuando un NPC golpeo por ultima vez el cuerpo de cada jugador (playerId -> momento).
    // Lo apunta el "escuchador" de golpes (HitSink, abajo) y lo usa BodiesSync para saber
    // si la vida que ha perdido el cuerpo es de un NPC (se le manda al jugador) o de otro
    // jugador (fuego amigo: se ignora, estamos en modo cooperativo).
    static std::unordered_map<uint32_t, std::chrono::steady_clock::time_point> g_bodyNpcHitAt;

    // Vida que un cuerpo de jugador me ha quitado a MI (no deberia pasar, pero si su IA
    // llega a dar un golpe antes de que la calmemos, se la devolvemos: modo cooperativo).
    static float g_friendlyHeal = 0.0f;

    // Convierte el cuerpo de un jugador remoto en una MARIONETA: un muneco que solo se
    // mueve con lo que llega por la red, sin decisiones propias. El cuerpo es un NPC (lo
    // crea placeatme), y un NPC tiene IA: decide si pelea, a quien ataca, si huye... Por
    // eso actuaba como un enemigo. Aqui le quitamos todo eso:
    //  - kAttackingDisabled / kCastingDisabled: el motor no le deja atacar ni lanzar nada.
    //  - kAngryWithPlayer / kAttackOnSight: borrar el "enfado" (p. ej. si le diste sin querer).
    //  - Agresividad y ayuda a 0: no empieza peleas ni se mete en las de otros.
    //  - Si aun asi entra en combate, lo sacamos (StopCombat).
    // Se llama en cada tick porque la IA del juego puede volver a cambiar estas cosas.
    static void MakePuppet(RE::Actor* a)
    {
        using F = RE::Actor::BOOL_FLAGS;
        a->boolFlags.set(F::kAttackingDisabled, F::kCastingDisabled, F::kDoNotShowOnStealthMeter);
        a->boolFlags.reset(F::kAngryWithPlayer, F::kAttackOnSight);
        if (auto* avs = RE::ActorValue::GetSingleton()) {
            if (avs->aggression && a->GetActorValue(*avs->aggression) != 0.0f)
                a->SetActorValue(*avs->aggression, 0.0f);     // 0 = "no agresivo"
            if (avs->assistance && a->GetActorValue(*avs->assistance) != 0.0f)
                a->SetActorValue(*avs->assistance, 0.0f);     // 0 = "no ayuda a nadie"
        }
        if (a->IsInCombat()) a->StopCombat();
    }

    // Escuchador de golpes del juego (TESHitEvent). El juego llama a ProcessEvent cada vez
    // que algo golpea a algo, en el hilo principal.
    class HitSink : public RE::BSTEventSink<RE::TESHitEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent& a_event,
                                              RE::BSTEventSource<RE::TESHitEvent>*) override
        {
            auto* target = a_event.target.get();
            auto* cause = a_event.cause.get();
            if (!target || !cause) return RE::BSEventNotifyControl::kContinue;
            const uint32_t tid = target->GetFormID();
            const uint32_t cid = cause->GetFormID();
            // Un cuerpo de jugador me ha pegado a MI: apuntar esa vida para devolvermela.
            if (tid == 0x14) {
                for (auto& [pid, fid] : g_bodies) {
                    if (fid == cid) {
                        const auto& h = a_event.hitData;
                        g_friendlyHeal += (std::max)(h.healthDamage, h.totalDamage);   // (std::max) entre parentesis: Windows.h define una macro "max" que lo rompe
                        break;
                    }
                }
                return RE::BSEventNotifyControl::kContinue;
            }
            // Quien pega: si es mi jugador (0x14) u otro cuerpo de jugador, es fuego amigo.
            if (cid == 0x14) return RE::BSEventNotifyControl::kContinue;
            for (auto& [pid, fid] : g_bodies)
                if (fid == cid) return RE::BSEventNotifyControl::kContinue;
            // A quien pega: solo nos interesan los cuerpos de jugador.
            for (auto& [pid, fid] : g_bodies) {
                if (fid == tid) {
                    g_bodyNpcHitAt[pid] = std::chrono::steady_clock::now();
                    break;
                }
            }
            return RE::BSEventNotifyControl::kContinue;
        }
    };
    static HitSink g_hitSink;

    // ================= OBJETOS Y CONTENEDORES =================
    // Escuchador de "un objeto cambio de contenedor" (TESContainerChangedEvent). El juego
    // lo lanza cada vez que algo entra o sale de un inventario. Solo nos interesan los
    // movimientos de MI jugador (FormID 0x14):
    //  - del mundo a mi (oldContainer = 0): he cogido un objeto del suelo/estanteria.
    //  - de un contenedor a mi, o de mi a un contenedor: cofre, cadaver, caja...
    // Esos cambios se mandan a los demas (WorldItem) para que su mundo quede igual.
    // Ojo: cuando aplicamos los cambios de OTRO jugador, el movimiento no es de 0x14,
    // asi que no se vuelve a mandar (no hay bucle infinito de mensajes).
    // OBJETOS SOLTADOS AL SUELO. El objeto que crea el juego al soltar tiene un FormID
    // temporal (>= 0xFF000000), distinto en cada maquina. Para poder decir luego "alguien
    // lo ha recogido" lo identificamos por (jugador que lo solto, FormID en SU juego):
    //  - g_myDrops: los que solte YO (su FormID en mi juego).
    //  - g_dropCopies: (jugador, FormID suyo) -> mi copia; g_dropCopyOrigin al reves.
    static uint64_t DropKey(uint32_t player, uint32_t ref) { return (uint64_t(player) << 32) | ref; }
    static std::unordered_set<uint32_t> g_myDrops;
    static std::unordered_map<uint64_t, uint32_t> g_dropCopies;
    static std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> g_dropCopyOrigin;

    class ContainerSink : public RE::BSTEventSink<RE::TESContainerChangedEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::TESContainerChangedEvent& e,
                                              RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
        {
            auto& net = Network::NetworkClient::GetInstance();
            if (!net.IsConnected()) return RE::BSEventNotifyControl::kContinue;
            const bool aMi = e.newContainerFormID == 0x14;
            const bool deMi = e.oldContainerFormID == 0x14;
            if (aMi == deMi) return RE::BSEventNotifyControl::kContinue;   // no me afecta
            const uint32_t otro = aMi ? e.oldContainerFormID : e.newContainerFormID;
            const int32_t n = e.itemCount < 0 ? -e.itemCount : e.itemCount;
            if (n <= 0) return RE::BSEventNotifyControl::kContinue;

            Network::WorldItemMsg m{};
            m.playerId = net.GetPlayerId();
            m.baseId = e.baseObjectFormID;
            if (otro == 0) {
                if (aMi) {
                    // Del mundo a mi = lo he cogido del suelo. Solo si el objeto es "fijo" del
                    // mundo (FormID < 0xFF000000): los creados en partida tienen otro FormID en
                    // cada maquina (esos los recoge cada uno en su copia sin avisar).
                    const uint32_t r = e.referenceFormID;
                    if (r == 0) return RE::BSEventNotifyControl::kContinue;
                    m.kind = static_cast<uint8_t>(Network::WorldItemKind::PickUp);
                    m.count = n;
                    if (r < 0xFF000000) {
                        m.refId = r;                  // objeto fijo: mismo FormID en todos
                        m.originId = 0;
                    } else if (auto c = g_dropCopyOrigin.find(r); c != g_dropCopyOrigin.end()) {
                        // Es mi COPIA de algo que solto otro jugador: lo identificamos por
                        // quien lo solto y el FormID que tiene en SU juego.
                        m.originId = c->second.first;
                        m.refId = c->second.second;
                        g_dropCopies.erase(DropKey(c->second.first, c->second.second));
                        g_dropCopyOrigin.erase(c);
                    } else if (g_myDrops.erase(r)) {
                        m.originId = net.GetPlayerId();   // lo solte yo y lo recojo yo
                        m.refId = r;
                    } else {
                        return RE::BSEventNotifyControl::kContinue;   // temporal que nadie conoce
                    }
                } else {
                    // De mi al mundo = he soltado el objeto al suelo. El juego crea un ref
                    // nuevo (temporal, distinto en cada maquina): no se puede referenciar,
                    // asi que mandamos el objeto base, la cantidad y donde cayo.
                    // shortcut: sin mods del objeto (OMODs), cuando se mueva el objeto bindeado.
                    if (e.referenceFormID == 0)
                        return RE::BSEventNotifyControl::kContinue;
                    auto* rf = RE::TESForm::GetFormByID(e.referenceFormID);
                    auto* ref = rf ? rf->As<RE::TESObjectREFR>() : nullptr;
                    if (!ref) return RE::BSEventNotifyControl::kContinue;
                    m.kind = static_cast<uint8_t>(Network::WorldItemKind::Drop);
                    m.count = n;
                    m.refId = e.referenceFormID;      // su FormID en MI juego (para recogerlo luego)
                    g_myDrops.insert(e.referenceFormID);
                    const auto pos = ref->GetPosition();
                    m.x = pos.x; m.y = pos.y; m.z = pos.z;
                    m.angX = ref->data.angle.x; m.angY = ref->data.angle.y; m.angZ = ref->data.angle.z;
                }
            } else {
                // Contenedor: tiene que ser "fijo" del mundo y no el cuerpo de un jugador.
                if (otro >= 0xFF000000) return RE::BSEventNotifyControl::kContinue;
                for (auto& [pid, fid] : g_bodies)
                    if (fid == otro) return RE::BSEventNotifyControl::kContinue;
                m.kind = static_cast<uint8_t>(Network::WorldItemKind::Container);
                m.refId = otro;
                m.count = aMi ? -n : n;      // lo saque (-) o lo meti (+)
            }
            net.SendPacket(Network::MessageType::WorldItem, &m, sizeof(m));
            return RE::BSEventNotifyControl::kContinue;
        }
    };
    static ContainerSink g_containerSink;

    // ================= PUERTAS =================
    // Cuando MI jugador usa una puerta, la vigilamos 10 s: al usarla, la puerta tarda en
    // abrirse (animacion), y si tiene cerradura puede que la abras con la ganzua un rato
    // despues. Cada vez que su estado (abierta / con llave) cambia, lo mandamos.
    struct DoorWatch {
        std::chrono::steady_clock::time_point hasta;   // dejar de vigilar en este momento
        int open = -1, locked = -1;                    // ultimo estado enviado (-1 = ninguno)
    };
    static std::unordered_map<uint32_t, DoorWatch> g_doorWatch;   // doorId -> vigilancia

    static bool DoorIsOpen(const RE::TESObjectREFR* ref)
    {
        const auto st = RE::BGSOpenCloseForm::GetOpenState(ref);
        return st == RE::BGSOpenCloseForm::OPEN_STATE::kOpen || st == RE::BGSOpenCloseForm::OPEN_STATE::kOpening;
    }

    // Escuchador de "algo se ha activado" (TESActivateEvent): pulsar E sobre una puerta,
    // un interruptor, un objeto... Nos quedamos con las puertas que activa MI jugador.
    class ActivateSink : public RE::BSTEventSink<RE::TESActivateEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent& e,
                                              RE::BSTEventSource<RE::TESActivateEvent>*) override
        {
            auto* obj = e.objectActivated.get();
            auto* who = e.actionRef.get();
            if (!obj || !who || who->GetFormID() != 0x14) return RE::BSEventNotifyControl::kContinue;
            const uint32_t id = obj->GetFormID();
            if (id >= 0xFF000000) return RE::BSEventNotifyControl::kContinue;     // no es fija del mundo
            auto* base = obj->GetObjectReference();
            if (!base || !base->As<RE::TESObjectDOOR>()) return RE::BSEventNotifyControl::kContinue;
            g_doorWatch[id].hasta = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            return RE::BSEventNotifyControl::kContinue;
        }
    };
    static ActivateSink g_activateSink;

    // Cada tick (hilo principal): mandar los cambios de las puertas vigiladas y aplicar
    // las puertas que cambiaron los demas.
    static void SyncDoors(Network::NetworkClient& net)
    {
        const auto ahora = std::chrono::steady_clock::now();
        for (auto it = g_doorWatch.begin(); it != g_doorWatch.end();) {
            auto* f = RE::TESForm::GetFormByID(it->first);
            auto* ref = f ? f->As<RE::TESObjectREFR>() : nullptr;
            if (!ref || ahora > it->second.hasta) { it = g_doorWatch.erase(it); continue; }
            const int open = DoorIsOpen(ref) ? 1 : 0;
            auto* lock = ref->GetLock();
            const int locked = (lock && (lock->flags & 0x1)) ? 1 : 0;   // 0x1 = kLocked
            if (open != it->second.open || locked != it->second.locked) {
                it->second.open = open;
                it->second.locked = locked;
                Network::DoorStateMsg m{};
                m.doorId = it->first;
                m.open = static_cast<uint8_t>(open);
                m.locked = static_cast<uint8_t>(locked);
                net.SendPacket(Network::MessageType::DoorState, &m, sizeof(m));
            }
            ++it;
        }
        for (const auto& d : net.PopDoors()) {
            auto* f = RE::TESForm::GetFormByID(d.doorId);
            auto* ref = f ? f->As<RE::TESObjectREFR>() : nullptr;
            if (!ref) continue;
            if (auto* lock = ref->GetLock()) lock->SetLocked(d.locked != 0);
            if (DoorIsOpen(ref) != (d.open != 0))
                RE::BGSOpenCloseForm::SetOpenState(ref, d.open != 0, false);   // false = con animacion
            REX::INFO("[F4MP] puerta {:#x}: {}{}", d.doorId, d.open ? "abierta" : "cerrada", d.locked ? " (con llave)" : "");
        }
    }

    // Objetos que soltaron los demas, pendientes de crear en mi juego (uno a la vez).
    static std::vector<Network::WorldItemMsg> g_dropQueue;
    static bool g_dropPending = false;
    static std::chrono::steady_clock::time_point g_dropAt{};

    // Busca cerca de mi un objeto TEMPORAL (recien creado) de esa base que aun no sea de
    // nadie. Es como FindNearbyActor, pero para cualquier objeto.
    static RE::TESObjectREFR* FindNewRef(uint32_t baseId)
    {
        auto* pl = RE::PlayerCharacter::GetSingleton();
        auto* cell = pl ? pl->GetParentCell() : nullptr;
        if (!cell) return nullptr;
        RE::TESObjectREFR* found = nullptr;
        cell->ForEachReferenceInRange(pl->GetPosition(), 600.0f, [&](RE::TESObjectREFR* ref) {
            if (!ref) return RE::BSContainer::ForEachResult::kContinue;
            const uint32_t id = ref->GetFormID();
            auto* base = ref->GetObjectReference();
            if (id >= 0xFF000000 && base && base->GetFormID() == baseId &&
                !g_myDrops.contains(id) && !g_dropCopyOrigin.contains(id)) {
                found = ref;
                return RE::BSContainer::ForEachResult::kStop;
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });
        return found;
    }

    // Crea en mi juego, uno a uno, los objetos que soltaron los demas. El juego no nos da
    // (en CommonLibF4) una forma directa de crear un objeto en una posicion, asi que lo
    // hacemos como con los cuerpos: placeatme junto a mi, buscarlo, y moverlo a su sitio.
    static void ProcessDrops()
    {
        if (g_dropPending) {
            if (std::chrono::duration<float>(std::chrono::steady_clock::now() - g_dropAt).count() < 0.3f) return;
            g_dropPending = false;
            const auto w = g_dropQueue.front();
            g_dropQueue.erase(g_dropQueue.begin());
            if (auto* ref = FindNewRef(w.baseId)) {
                ref->SetPosition(RE::NiPoint3{ w.x, w.y, w.z }, true);
                ref->SetAngleOnReference(RE::NiPoint3{ w.angX, w.angY, w.angZ });
                if (w.count > 1 && ref->extraList)            // el stack entero en un solo objeto
                    ref->extraList->SetCount(static_cast<std::int16_t>((std::min)(w.count, 32767)));
                g_dropCopies[DropKey(w.playerId, w.refId)] = ref->GetFormID();
                g_dropCopyOrigin[ref->GetFormID()] = { w.playerId, w.refId };
                REX::INFO("[F4MP] jug {} solto {:#x} x{}: mi copia {:#x}", w.playerId, w.baseId, w.count, ref->GetFormID());
            } else {
                REX::WARN("[F4MP] no encontre la copia del objeto soltado {:#x}", w.baseId);
            }
            return;
        }
        if (g_dropQueue.empty()) return;
        char cmd[64];
        std::snprintf(cmd, sizeof(cmd), "player.placeatme %X 1", g_dropQueue.front().baseId);
        RE::Console::ExecuteCommand(cmd);
        g_dropPending = true;
        g_dropAt = std::chrono::steady_clock::now();
    }

    // Aplica en MI mundo los cambios de objetos que hicieron los demas jugadores.
    static void ApplyWorldItems(Network::NetworkClient& net)
    {
        for (const auto& w : net.PopWorldItems()) {
            if (w.kind == static_cast<uint8_t>(Network::WorldItemKind::Drop)) {
                // Otro jugador solto un objeto al suelo: aqui no hay un ref que buscar (es
                // temporal en su juego). Creamos el mismo objeto en el mismo sitio, con el
                // stack completo en un solo ref, como hace el propio juego al soltar.
                // Se crean de uno en uno con placeatme (tarda un poco): a la cola.
                if (w.count > 0 && w.count <= 100000 && g_dropQueue.size() < 64)
                    g_dropQueue.push_back(w);
                continue;
            }
            // Recoger: averiguar que objeto es en MI juego.
            uint32_t local = w.refId;
            if (w.kind == static_cast<uint8_t>(Network::WorldItemKind::PickUp) && w.originId != 0) {
                if (w.originId == net.GetPlayerId()) {
                    g_myDrops.erase(w.refId);                 // lo solte yo; lo recogio otro
                } else {
                    auto c = g_dropCopies.find(DropKey(w.originId, w.refId));
                    if (c == g_dropCopies.end()) continue;    // no tengo copia de ese objeto
                    local = c->second;
                    g_dropCopyOrigin.erase(local);
                    g_dropCopies.erase(c);
                }
            }
            auto* rf = RE::TESForm::GetFormByID(local);
            auto* ref = rf ? rf->As<RE::TESObjectREFR>() : nullptr;
            if (!ref) continue;                        // no lo tengo (otra zona / otro mod)
            if (w.kind == static_cast<uint8_t>(Network::WorldItemKind::PickUp)) {
                // Otro jugador se lo llevo: aqui lo ocultamos para que no haya dos.
                ref->Disable();
                if (local >= 0xFF000000) ref->SetWantsDelete(true);   // era temporal: que se borre
                REX::INFO("[F4MP] jug {} cogio {:#x}: lo oculto aqui", w.playerId, local);
            } else if (w.kind == static_cast<uint8_t>(Network::WorldItemKind::Container)) {
                auto* bf = RE::TESForm::GetFormByID(w.baseId);
                auto* obj = bf ? bf->As<RE::TESBoundObject>() : nullptr;
                if (!obj || w.count == 0 || w.count > 100000 || w.count < -100000) continue;
                if (w.count < 0) {
                    RE::TESObjectREFR::RemoveItemData rd(obj, -w.count);
                    ref->RemoveItem(rd);
                } else {
                    ref->AddObjectToContainer(obj, nullptr, w.count, nullptr, RE::ITEM_REMOVE_REASON::kNone);
                }
                REX::INFO("[F4MP] jug {}: contenedor {:#x} {:+d} x {:#x}", w.playerId, w.refId, w.count, w.baseId);
            }
        }
    }

    // Borra un cuerpo por API (mas fiable que comandos de consola). Disable lo oculta
    // al instante; SetWantsDelete + MarkAsDeleted hacen que el juego lo elimine y NO lo
    // guarde en la partida (los actores de placeatme son persistentes; asi evitamos que
    // se acumulen "muñecos fantasma" en el save).
    static void DespawnBody(uint32_t fid)
    {
        auto* form = RE::TESForm::GetFormByID(fid);
        auto* ref = form ? form->As<RE::TESObjectREFR>() : nullptr;
        if (!ref) return;
        ref->Disable();
        ref->SetWantsDelete(true);
        ref->MarkAsDeleted();
    }

    // Equipo que ya le hemos puesto a cada cuerpo (pid -> FormIDs ordenados), para tocar
    // el inventario SOLO cuando el jugador cambia algo (no 60 veces por segundo).
    struct BodyEquipState { std::vector<uint32_t> items; std::vector<uint32_t> arma; bool limpio = false; };
    static std::unordered_map<uint32_t, BodyEquipState> g_equipState;

    static void EquipForm(RE::Actor* actor, RE::TESForm* form, bool equipar)
    {
        auto* obj = form ? form->As<RE::TESBoundObject>() : nullptr;
        auto* mgr = RE::ActorEquipManager::GetSingleton();
        if (!obj || !mgr) return;
        RE::BGSObjectInstance inst(obj, nullptr);
        if (equipar) {
            // Para equipar algo, el cuerpo tiene que TENERLO en el inventario: se lo damos.
            if (!actor->inventoryList || actor->inventoryList->GetItemCount(obj) == 0)
                actor->AddObjectToContainer(obj, nullptr, 1, nullptr, RE::ITEM_REMOVE_REASON::kNone);
            // (actor, objeto, stack, cantidad, ranura, encolar, forzar, sonidos, aplicarYa, bloquear)
            mgr->EquipObject(actor, inst, 0, 1, nullptr, false, true, false, true, false);
        } else {
            mgr->UnequipObject(actor, &inst, 1, nullptr, 0, false, true, false, true, nullptr);
        }
    }

    // Reproduce en el cuerpo un disparo o una recarga. Mandamos el EVENTO de animacion;
    // como no sabemos aun que nombre acepta el grafo del cuerpo, probamos varios en orden y
    // nos quedamos con el primero que el juego acepta (y lo apuntamos en el log, una vez).
    static void PlayAction(RE::Actor* actor, uint8_t action)
    {
        static const char* kFire[]   = { "weaponFire", "WeaponFire", "attackStart", "FireWeapon" };
        static const char* kReload[] = { "reloadStart", "ReloadStart", "Reload", "reloadState" };
        static int s_fireOk = -1, s_reloadOk = -1;     // indice del evento que funciono
        const bool esDisparo = action == static_cast<uint8_t>(Network::PlayerActionType::Fire);
        const char** lista = esDisparo ? kFire : kReload;
        int& ok = esDisparo ? s_fireOk : s_reloadOk;

        // Para disparar, el arma tiene que estar en la mano.
        if (!actor->GetWeaponMagicDrawn()) actor->DrawWeaponMagicHands(true);

        if (ok >= 0) {                                 // ya sabemos cual funciona
            actor->NotifyAnimationGraphImpl(lista[ok]);
            return;
        }
        for (int i = 0; i < 4; ++i) {
            if (actor->NotifyAnimationGraphImpl(lista[i])) {
                ok = i;
                REX::INFO("[F4MP] accion {}: el grafo acepta el evento '{}'", esDisparo ? "disparo" : "recarga", lista[i]);
                return;
            }
        }
        static int s_avisos = 0;
        if (s_avisos++ < 5)
            REX::WARN("[F4MP] accion {}: el grafo no acepto ningun evento conocido", esDisparo ? "disparo" : "recarga");
    }

    // Pone en la mano del cuerpo el arma principal CON SUS MODS (la misma configuracion que
    // el jugador). Pasos: quitarle las copias que tuviera de esa arma, darle una nueva,
    // montarle cada mod en el inventario y equiparla.
    static void ApplyWeapon(uint32_t pid, RE::Actor* actor, const Network::PlayerEquipmentMsg& eq, uint32_t armaAnterior)
    {
        auto* mgr = RE::ActorEquipManager::GetSingleton();
        if (!mgr) return;
        if (eq.weaponId == 0) {                                // ahora va a punos
            if (armaAnterior) EquipForm(actor, RE::TESForm::GetFormByID(armaAnterior), false);
            REX::INFO("[F4MP] jug {}: sin arma (punos)", pid);
            return;
        }
        auto* wf = RE::TESForm::GetFormByID(eq.weaponId);
        auto* weap = wf ? wf->As<RE::TESBoundObject>() : nullptr;
        if (!weap) { REX::WARN("[F4MP] jug {}: arma {:#x} desconocida aqui", pid, eq.weaponId); return; }

        // 1) Fuera las copias viejas (podrian tener otros mods).
        if (actor->inventoryList) {
            const auto n = actor->inventoryList->GetItemCount(weap);
            if (n > 0) {
                RE::TESObjectREFR::RemoveItemData rd(weap, static_cast<std::int32_t>(n));
                actor->RemoveItem(rd);
            }
        }
        // 2) Una copia nueva, "de fabrica".
        actor->AddObjectToContainer(weap, nullptr, 1, nullptr, RE::ITEM_REMOVE_REASON::kNone);
        // 3) Montar cada mod en esa copia (la pila 0 del objeto en el inventario).
        int montados = 0;
        for (uint8_t i = 0; i < eq.numMods && i < std::size(eq.mods); ++i) {
            auto* mf = RE::TESForm::GetFormByID(eq.mods[i].modId);
            auto* mod = mf ? mf->As<RE::BGSMod::Attachment::Mod>() : nullptr;
            if (!mod) continue;
            bool ok = false;
            RE::BGSInventoryItem::ModifyModDataFunctor escribir(mod, static_cast<std::int8_t>(eq.mods[i].index), true, &ok);
            RE::BGSInventoryItem::CheckStackIDFunctor pila0(0);
            actor->FindAndWriteStackDataForInventoryItem(weap, pila0, escribir);
            if (ok) montados++;
        }
        // 4) Equipar. El ultimo "true" (locked) bloquea el arma para que la IA del cuerpo
        //    no la cambie por otra "mejor" de su inventario.
        RE::BGSObjectInstance inst(weap, nullptr);
        mgr->EquipObject(actor, inst, 0, 1, nullptr, false, true, false, true, true);
        REX::INFO("[F4MP] jug {}: arma {:#x} equipada con {}/{} mods", pid, eq.weaponId, montados, eq.numMods);

        // Si ya la tenia en la mano, guardar y volver a sacar para que se vea la nueva.
        auto an = g_animState.find(pid);
        if (an != g_animState.end() && an->second.weaponDrawn) {
            actor->DrawWeaponMagicHands(false);
            actor->DrawWeaponMagicHands(true);
        }
    }

    // Viste al cuerpo con el equipo que manda su jugador.
    static void ApplyEquipment(uint32_t pid, RE::Actor* actor)
    {
        Network::PlayerEquipmentMsg eq{};
        if (!Network::NetworkClient::GetInstance().GetEquipment(pid, eq)) return;  // aun no llego
        std::vector<uint32_t> nuevo(eq.items, eq.items + std::min<uint32_t>(eq.count, 32));
        std::sort(nuevo.begin(), nuevo.end());

        // "Firma" del arma: su ID + los IDs de sus mods. Si cambia algo, hay que rehacerla.
        std::vector<uint32_t> firmaArma{ eq.weaponId };
        for (uint8_t i = 0; i < eq.numMods && i < std::size(eq.mods); ++i) firmaArma.push_back(eq.mods[i].modId);

        BodyEquipState& st = g_equipState[pid];
        if (st.limpio && nuevo == st.items && firmaArma == st.arma) return;   // nada nuevo: no tocar

        if (!st.limpio) {
            // Primera vez: el cuerpo es una copia de TU personaje (placeatme 7) y viene con
            // TU ropa. Se la quitamos toda antes de ponerle la del otro jugador.
            std::vector<RE::TESForm*> puesto;
            if (auto* inv = actor->inventoryList) {
                inv->rwLock.lock_read();
                for (auto& item : inv->data) {
                    auto* obj = item.object;
                    if (!obj || !(obj->Is(RE::ENUM_FORM_ID::kARMO) || obj->Is(RE::ENUM_FORM_ID::kWEAP))) continue;
                    for (auto* s = item.stackData.get(); s; s = s->nextStack.get())
                        if (s->IsEquipped()) { puesto.push_back(obj); break; }
                }
                inv->rwLock.unlock_read();
            }
            // (Desequipamos FUERA del candado: desequipar modifica el inventario.)
            for (auto* f : puesto) EquipForm(actor, f, false);
            st.items.clear();
            st.arma.clear();
            st.limpio = true;
        }

        // Arma principal (con sus mods), solo si ha cambiado.
        if (firmaArma != st.arma) {
            ApplyWeapon(pid, actor, eq, st.arma.empty() ? 0 : st.arma[0]);
            st.arma = firmaArma;
        }
        if (nuevo == st.items) return;                         // la ropa no cambio

        // Quitar lo que ya no lleva y poner lo nuevo.
        for (uint32_t fid : st.items)
            if (!std::binary_search(nuevo.begin(), nuevo.end(), fid))
                EquipForm(actor, RE::TESForm::GetFormByID(fid), false);
        int puestos = 0, desconocidos = 0;
        for (uint32_t fid : nuevo) {
            if (std::binary_search(st.items.begin(), st.items.end(), fid)) continue;
            auto* f = RE::TESForm::GetFormByID(fid);
            if (!f) { desconocidos++; continue; }            // objeto de un mod que aqui no esta
            EquipForm(actor, f, true);
            puestos++;
        }
        REX::INFO("[F4MP] jug {}: equipo aplicado ({} nuevos, {} desconocidos, {} en total)",
            pid, puestos, desconocidos, nuevo.size());
        // Si el jugador ya tenia el arma EN LA MANO, el cuerpo la saco antes de tenerla
        // (con los punos). Al cambiar el arma, la guardamos y la volvemos a sacar para que
        // aparezca la nueva en la mano.
        if (puestos > 0) {
            auto an = g_animState.find(pid);
            if (an != g_animState.end() && an->second.weaponDrawn) {
                actor->DrawWeaponMagicHands(false);
                actor->DrawWeaponMagicHands(true);
            }
        }
        st.items = std::move(nuevo);
    }

    // Se ejecuta en el hilo PRINCIPAL: crea/mueve un cuerpo por cada jugador remoto.
    static void BodiesSync()
    {
        auto& net = Network::NetworkClient::GetInstance();
        if (!net.IsConnected()) {
            // Desconectado: despawnear cualquier cuerpo que haya quedado.
            for (auto& [pid, fid] : g_bodies) {
                DespawnBody(fid);
            }
            if (!g_bodies.empty()) {
                REX::INFO("[F4MP] desconectado: {} cuerpo(s) despawneado(s)", g_bodies.size());
                g_bodies.clear();
            }
            g_lastHeading.clear();
            g_animState.clear();
            g_equipState.clear();
            g_bodyNpcHitAt.clear();
            g_doorWatch.clear();
            g_myDrops.clear(); g_dropCopies.clear(); g_dropCopyOrigin.clear();
            g_dropQueue.clear(); g_dropPending = false;
            return;
        }
        auto remotos = net.GetRemotePlayers();

        auto ahora = std::chrono::steady_clock::now();  // para el throttle del log


        // 0. Limpiar cuerpos de jugadores que ya no estan conectados.
        std::vector<uint32_t> muertos;
        for (auto& [pid, fid] : g_bodies) {
            if (remotos.find(pid) == remotos.end()) muertos.push_back(pid);
        }
        for (uint32_t pid : muertos) {
            uint32_t fid = g_bodies[pid];
            DespawnBody(fid);   // borrado fiable por API (Disable + MarkAsDeleted)
            g_bodies.erase(pid);
            g_lastHeading.erase(pid);
            g_animState.erase(pid);
            g_equipState.erase(pid);
            g_bodyNpcHitAt.erase(pid);
            REX::INFO("[F4MP] cuerpo eliminado (jugador {} desconectado, actor {:#x})", pid, fid);
        }

        // Acciones puntuales (disparos, recargas) llegadas desde el ultimo tick.
        const auto acciones = net.PopActions();

        // Objetos cogidos y contenedores cambiados por los demas jugadores.
        ApplyWorldItems(net);
        ProcessDrops();

        // Puertas: mandar las mias y aplicar las de los demas.
        SyncDoors(net);

        // Fuego amigo: devolverme la vida que me haya quitado un cuerpo de jugador.
        if (g_friendlyHeal > 0.0f) {
            auto* yo = RE::PlayerCharacter::GetSingleton();
            const auto* hp = HealthAV();
            if (yo && hp && !yo->IsDead(false)) yo->RestoreActorValue(*hp, g_friendlyHeal);
            g_friendlyHeal = 0.0f;
        }

        // Danio que me han hecho los NPCs en la maquina de otro jugador (normalmente el
        // host, donde los NPCs atacan a mi cuerpo). Me lo quito a mi mismo.
        if (const float danio = net.PopPlayerDamage(); danio > 0.0f) {
            auto* yo = RE::PlayerCharacter::GetSingleton();
            const auto* hp = HealthAV();
            if (yo && hp && !yo->IsDead(false)) {
                yo->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, *hp, -danio);
                if (yo->GetActorValue(*hp) <= 0.0f && !yo->IsDead(false))
                    yo->KillImpl(nullptr, danio, true, false);   // por si el motor no lo hace solo
            }
        }

        // 1. Mover suavemente los cuerpos hacia la posicion de su jugador.
        for (auto& [pid, fid] : g_bodies) {
            auto it = remotos.find(pid);
            if (it == remotos.end()) continue;
            auto* form = RE::TESForm::GetFormByID(fid);
            auto* actor = form ? form->As<RE::Actor>() : nullptr;
            if (!actor) continue;

            // Marioneta: sin IA de combate (no ataca, no se enfada, no pelea).
            MakePuppet(actor);

            // Ropa y armas del jugador remoto (solo hace algo cuando cambian).
            ApplyEquipment(pid, actor);

            // MODO COOPERATIVO: el cuerpo de otro jugador no puede morir en MI juego. Si
            // pierde vida aqui, se la devolvemos entera cada tick: su vida "de verdad" es
            // la de su propio juego. PERO si se la ha quitado un NPC (hace < 1 s), esa
            // perdida se la mandamos al jugador para que la sufra en su juego. Si se la ha
            // quitado un jugador (fuego amigo), no se manda nada.
            if (const auto* hp = HealthAV()) {
                const float maxHp = actor->GetPermanentActorValue(*hp);
                const float cur = actor->GetActorValue(*hp);
                if (maxHp > 0.0f && cur < maxHp) {
                    auto hit = g_bodyNpcHitAt.find(pid);
                    if (hit != g_bodyNpcHitAt.end() &&
                        std::chrono::duration<float>(ahora - hit->second).count() < 1.0f) {
                        Network::PlayerDamageMsg d{};
                        d.targetId = pid;
                        d.amount = maxHp - cur;
                        net.SendPacket(Network::MessageType::PlayerDamage, &d, sizeof(d));
                    }
                    SetHealth(actor, *hp, maxHp);
                }
            }

            // Disparos / recargas recibidos para ESTE jugador.
            for (const auto& a : acciones) {
                if (a.playerId != pid) continue;
                PlayAction(actor, a.action);
            }

            // Una sola vez, cuando el grafo ya esta cargado, volcar sus variables.
            if (!g_graphDumped) {
                float probe = 0.0f;
                if (actor->GetGraphVariableImplFloat("Speed", probe)) {  // grafo listo
                    g_graphDumped = true;
                    DumpGraphVars(actor);
                }
            }

            const RE::NiPoint3 objetivo{ it->second.x, it->second.y, it->second.z };
            const RE::NiPoint3 actual = actor->GetPosition();
            const RE::NiPoint3 delta = objetivo - actual;
            const float dist = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);

            const auto& rp = it->second;
            BodyAnimState& st = g_animState[pid];

            // Velocidad suavizada (la que llega salta mucho frame a frame en el emisor).
            const float rawSpeed = (rp.speed > 0.0f && rp.speed < 1000.0f) ? rp.speed : 0.0f;
            st.smoothSpeed = st.smoothSpeed * 0.85f + rawSpeed * 0.15f;

            // ---- MOVIMIENTO: seguimiento SUAVE por posicion (fluido, como te gustaba) ----
            // Volvemos a SetPosition porque la velocidad del controlador no movia bien el
            // cuerpo (se veia a teletransportes). La animacion la resolvemos aparte, abajo,
            // diciendole al grafo que esta "sincronizado" (bIsSynced) para que respete la
            // velocidad que le fijamos aunque el cuerpo no se mueva por fisica.
            if (dist > 1500.0f) {
                actor->SetPosition(objetivo, true);   // teletransporte (spawn / viaje rapido)
            } else {
                const float alpha = 0.35f;            // suavizado por tick (~60/s)
                RE::NiPoint3 nueva{ actual.x + delta.x * alpha,
                                    actual.y + delta.y * alpha,
                                    actual.z + delta.z * alpha };
                actor->SetPosition(nueva, true);
            }

            // Rotacion: mirar hacia donde MIRA el jugador (SetHeading no reinicia la anim).
            actor->SetHeading(it->second.angleZ);

            // ---- ANIMACION ----
            // Decir al grafo que el cuerpo esta SINCRONIZADO / controlado desde fuera, para
            // que USE la velocidad que le fijamos y no la recalcule a 0 (que es lo que hacia
            // que la animacion se congelara al no moverse el cuerpo por fisica).
            actor->SetGraphVariableBool("bIsSynced", true);
            g_lastOkSpeed = actor->SetGraphVariableFloat("Speed", st.smoothSpeed);
            g_lastOkDir   = actor->SetGraphVariableFloat("Direction", rp.moveDir);

            // Estado con HISTERESIS (umbral distinto para arrancar y parar, sin vibrar).
            const bool wantMoving = st.moving   ? (st.smoothSpeed >   8.0f) : (st.smoothSpeed >  30.0f);
            const bool wantSprint = st.sprinting? (st.smoothSpeed > 250.0f) : (st.smoothSpeed > 340.0f);

            actor->SetGraphVariableBool("IsSprinting", wantSprint);
            // ---- AGACHARSE (sin parpadeo) ----
            // Antes: si el cuerpo no estaba agachado, llamabamos a SetSneaking CADA frame
            // (60 veces/s). Pero la IA del cuerpo lo vuelve a levantar, asi que se peleaban:
            // nosotros "agachate", la IA "levantate"... y la animacion se reiniciaba sin parar
            // (el "bug" que se veia). Ahora:
            //  1) FILTRO: solo aceptamos un cambio de agachado si lleva 100 ms estable. Un
            //     paquete suelto con otro valor ya no provoca levantarse/agacharse.
            //  2) En el CAMBIO: SetSneaking + evento SneakStart/SneakStop, una sola vez.
            //  3) Si la IA lo levanta igualmente, lo re-afirmamos como mucho cada 0,5 s, no
            //     cada frame, para que la animacion tenga tiempo de verse.
            if (rp.isSneaking != st.sneakRx) {
                st.sneakRx = rp.isSneaking;
                st.sneakRxSince = ahora;
            }
            const bool sneakEstable = std::chrono::duration<float>(ahora - st.sneakRxSince).count() > 0.10f;
            const bool sneakObjetivo = sneakEstable ? st.sneakRx : st.sneaking;

            // CLAVE (por que se levantaba): la IA del cuerpo decide cada poco si el NPC va
            // agachado o no, y como su paquete de IA no pide sigilo, lo levantaba. "forceSneak"
            // es el mismo interruptor que usa el comando de consola SetForceSneak: le dice a la
            // IA "este NPC VA agachado", y entonces deja de levantarlo. Es solo un bit en el
            // estado del actor (ActorState), asi que ponerlo cada frame no cuesta nada.
            actor->forceSneak = sneakObjetivo ? 1 : 0;

            // Las VARIABLES del grafo si se ponen cada frame: solo son datos, no reinician nada.
            actor->SetGraphVariableBool("IsSneaking", sneakObjetivo);
            actor->SetGraphVariableBool("bIsSneaking", sneakObjetivo);

            if (sneakObjetivo != st.sneaking) {
                if (actor->IsSneaking() != sneakObjetivo) actor->SetSneaking(sneakObjetivo);
                actor->NotifyAnimationGraphImpl(sneakObjetivo ? "SneakStart" : "SneakStop");
                st.sneaking = sneakObjetivo;
                st.lastSneakFix = ahora;
            } else if (actor->IsSneaking() != sneakObjetivo &&
                       std::chrono::duration<float>(ahora - st.lastSneakFix).count() > 0.5f) {
                actor->SetSneaking(sneakObjetivo);
                // Volver a mandar el evento: si la IA lo levanto, el grafo ya salio del
                // estado agachado y cambiar solo la variable no lo devuelve.
                actor->NotifyAnimationGraphImpl(sneakObjetivo ? "SneakStart" : "SneakStop");
                st.lastSneakFix = ahora;
                st.sneakFixes++;
            }

            // Arma en mano: al cambiar, desenfundar/enfundar (cambia la postura del cuerpo).
            if (st.weaponDrawn != rp.weaponDrawn) {
                actor->DrawWeaponMagicHands(rp.weaponDrawn);
                st.weaponDrawn = rp.weaponDrawn;
            }

            if (!st.init) {
                st.moving = wantMoving;
                st.sprinting = wantSprint;
                st.init = true;
            } else {
                if (wantMoving != st.moving) {
                    actor->NotifyAnimationGraphImpl(wantMoving ? "moveStart" : "moveStop");
                    st.moving = wantMoving;
                }
                if (wantSprint != st.sprinting) {
                    actor->NotifyAnimationGraphImpl(wantSprint ? "SprintStart" : "SprintStop");
                    st.sprinting = wantSprint;
                }
            }

            // Salto: variable cada frame + evento al despegar. Probamos varios nombres de
            // evento y registramos cual es valido (return true) para quedarnos con ese.
            // SALTO INFINITO (bug): al despegar mandabamos el evento de salto, pero al ATERRIZAR
            // no mandabamos nada. Poner IsJumping=false no basta: el grafo se queda en el estado
            // "en el aire" esperando un evento de aterrizaje que nunca llegaba.
            // Arreglo: (1) al despegar, mandamos SOLO el primer evento que el grafo acepte (antes
            // mandabamos 4 seguidos y se pisaban); (2) al aterrizar mandamos el aterrizaje y
            // devolvemos el grafo a andar/parado; (3) seguro: si el "salto" dura mas de 2 s
            // (paquete perdido), forzamos el aterrizaje.
            if (!rp.isJumping) st.jumpTimedOut = false;   // ya aterrizo de verdad: rearmar
            if (st.jumping && rp.isJumping &&
                std::chrono::duration<float>(ahora - st.jumpSince).count() > 2.0f)
                st.jumpTimedOut = true;               // seguro anti-salto-infinito
            // Si lo forzamos, ignoramos ese salto hasta que el emisor aterrice (si no,
            // volveria a "despegar" en el siguiente frame).
            const bool saltando = rp.isJumping && !st.jumpTimedOut;
            actor->SetGraphVariableBool("bInJumpState", saltando);
            actor->SetGraphVariableBool("IsJumping", saltando);
            if (st.jumping != saltando) {
                if (saltando) {
                    // La cadena de "else if" se para en el primer evento aceptado: solo se manda UNO.
                    const char* usado = "ninguno";
                    if      (actor->NotifyAnimationGraphImpl("JumpUp"))               usado = "JumpUp";
                    else if (actor->NotifyAnimationGraphImpl("jumpStart"))            usado = "jumpStart";
                    else if (actor->NotifyAnimationGraphImpl("JumpStandingStart"))    usado = "JumpStandingStart";
                    else if (actor->NotifyAnimationGraphImpl("JumpDirectionalStart")) usado = "JumpDirectionalStart";
                    st.jumpSince = ahora;
                    REX::INFO("[F4MP] salto: despegue con evento {}", usado);
                } else {
                    // Aterrizaje: probamos los nombres tipicos y apuntamos cual acepta el grafo.
                    const bool l1 = actor->NotifyAnimationGraphImpl("JumpLand");
                    const bool l2 = actor->NotifyAnimationGraphImpl("jumpLand");
                    const bool l3 = actor->NotifyAnimationGraphImpl("JumpLandEnd");
                    // Volver a la locomocion normal segun si se esta moviendo o no.
                    actor->NotifyAnimationGraphImpl(st.moving ? "moveStart" : "moveStop");
                    REX::INFO("[F4MP] salto: aterrizaje JumpLand={} jumpLand={} JumpLandEnd={}", l1, l2, l3);
                }
                st.jumping = saltando;
            }

            // Log throttled (1/s): mide el DESFASE cuerpo vs objetivo (para diagnosticar
            // la desincronizacion). Si 'desync' crece cuando el jugador se mueve, es que el
            // cuerpo no llega/se va; si el cuerpo va en direccion girada, se vera aqui.
            static std::chrono::steady_clock::time_point lastLog{};
            if (std::chrono::duration<float>(ahora - lastLog).count() > 1.0f) {
                lastLog = ahora;
                // DIAGNOSTICO: leer que Speed tiene el grafo AHORA (tras fijarla). Si sale
                // ~0, el motor nos la esta pisando (no ve al cuerpo moverse) -> hay que
                // moverlo de verdad. cc = si encontro el controlador fisico.
                float gSpeed = -1.0f;
                actor->GetGraphVariableImplFloat("Speed", gSpeed);
                float gDir = -99.0f;
                actor->GetGraphVariableImplFloat("Direction", gDir);
                const bool hasCC = actor->currentProcess && actor->currentProcess->middleHigh &&
                                   actor->currentProcess->middleHigh->charController.get();
                bool gSneak = false; actor->GetGraphVariableImplBool("IsSneaking", gSneak);
                // reafirm = cuantas veces tuvimos que volver a agachar al cuerpo porque su IA
                // lo levanto. Si sale alto (>2) mientras estas agachado, la IA sigue peleando.
                REX::INFO("[F4MP] jug {} | recibida={:.0f} | Speed={:.1f} | snkRx={} snkBody={} snkGrafo={} reafirm={} | salto={}",
                    pid, it->second.speed, gSpeed, rp.isSneaking, actor->IsSneaking(), gSneak, st.sneakFixes, rp.isJumping);
                st.sneakFixes = 0;
            }
        }

        // 2. Resolver un spawn pendiente (el placeatme es asincrono).
        if (g_spawnPending) {
            if (std::chrono::duration<float>(std::chrono::steady_clock::now() - g_spawnAt).count() > 0.4f) {
                RE::Actor* actor = FindNearbyActor(kDummyBase, ClaimedFormIds());
                if (actor && remotos.find(g_spawnFor) != remotos.end()) {
                    g_bodies[g_spawnFor] = actor->GetFormID();
                    // CALMAR LA IA del cuerpo: es un NPC y, si no, deambula por su cuenta y
                    // se va a otro sitio distinto del marcador. El "paquete de no hacer nada"
                    // hace que deje de moverse solo, pero sigue animandose cuando lo movemos
                    // nosotros con Actor::Move.
                    actor->InitiateDoNothingPackage();
                    actor->StopCombat();
                    MakePuppet(actor);
                    REX::INFO("[F4MP] cuerpo asignado a jugador {} (actor {:#x}), IA calmada", g_spawnFor, actor->GetFormID());
                }
                g_spawnPending = false;
            }
            return;  // un spawn a la vez
        }

        // 3. Iniciar un spawn para el primer jugador remoto sin cuerpo.
        for (auto& [pid, pos] : remotos) {
            if (g_bodies.find(pid) == g_bodies.end()) {
                RE::Console::ExecuteCommand("player.placeatme 7 1");
                g_spawnPending = true;
                g_spawnFor = pid;
                g_spawnAt = std::chrono::steady_clock::now();
                REX::INFO("[F4MP] spawneando cuerpo para jugador {}", pid);
                break;
            }
        }
    }

    // ================= NPCs (host autoritativo) =================
    // NPCs que este cliente ha "tomado" (les apagamos la IA para conducirlos), con lo que
    // necesitamos recordar de cada uno entre tick y tick. Clave = FormID.
    struct NpcDriveState {
        // --- movimiento ---
        RE::NiPoint3 netPos{};      // ultima posicion que mando el host
        RE::NiPoint3 vel{};         // velocidad estimada (unidades/segundo) entre los 2 ultimos paquetes
        std::chrono::steady_clock::time_point netTime{};  // cuando llego esa posicion
        bool havePos = false;       // ya tenemos al menos una posicion?
        // --- animacion (igual que BodyAnimState de los cuerpos de jugador) ---
        float smoothSpeed = 0.0f;   // velocidad suavizada que le damos al grafo
        bool moving = false;        // ultimo estado enviado al grafo (para disparar eventos solo al cambiar)
        bool sprinting = false;
        bool sneaking = false;
        bool animInit = false;      // ya hemos fijado el estado inicial?
        // --- muerte ---
        bool dead = false;          // el host dijo que esta muerto y ya lo matamos aqui
        // --- vida ---
        float lastHp = 0.0f;        // vida que le pusimos en el tick anterior (la del host)
        bool hpInit = false;        // ya le hemos puesto la vida del host al menos una vez?
        // --- combate ---
        bool weaponDrawn = false;   // ultimo estado de arma que le aplicamos
        uint8_t lastGun = 0;        // ultimo gun recibido (para detectar cuando EMPIEZA a disparar)
        std::chrono::steady_clock::time_point lastFire{};    // ultimo disparo reproducido
        std::chrono::steady_clock::time_point lastDrawFix{}; // ultima vez que re-afirmamos el arma
    };
    static std::unordered_map<uint32_t, NpcDriveState> g_drivenNpcs;

    // HOST: para calcular la velocidad de cada NPC necesitamos recordar donde estaba en el
    // envio anterior (velocidad = distancia recorrida / tiempo transcurrido). Clave = FormID.
    struct NpcSendState {
        RE::NiPoint3 lastPos{};
        std::chrono::steady_clock::time_point lastTime{};
    };
    static std::unordered_map<uint32_t, NpcSendState> g_npcSendState;

    // CLIENTE: NPCs creados en partida en el host. Como su FormID no existe en mi juego,
    // creo una copia (placeatme de su base) y apunto la pareja: FormID del host -> FormID
    // de mi copia. Se crea una a la vez (placeatme tarda un poco), como los cuerpos.
    static std::unordered_map<uint32_t, uint32_t> g_npcCopies;   // FormID host -> FormID local
    static uint32_t g_npcSpawnFor = 0;                            // FormID host que estoy creando
    static uint32_t g_npcSpawnBase = 0;
    static std::chrono::steady_clock::time_point g_npcSpawnAt{};

    // FormID en MI juego del NPC que el host llama hostFid (igual si es fijo del mundo).
    static uint32_t LocalNpcFid(uint32_t hostFid)
    {
        auto it = g_npcCopies.find(hostFid);
        return it != g_npcCopies.end() ? it->second : hostFid;
    }

    // CLIENTE: deja de conducir la animacion de un NPC. Si no quitamos bIsSynced, su grafo
    // seguiria "obedeciendo" la ultima Speed que le pusimos aunque ya no lo controlemos.
    // Restauramos el paquete de IA original para que el NPC recupere su comportamiento normal.
    static void ReleaseNpcAnim(uint32_t fid)
    {
        auto* form = RE::TESForm::GetFormByID(LocalNpcFid(fid));
        auto* actor = form ? form->As<RE::Actor>() : nullptr;
        if (actor) {
            actor->SetGraphVariableBool("bIsSynced", false);
            actor->forceSneak = 0;               // devolverle a su IA la decision de agacharse
            // Restaurar el paquete de IA original para que el NPC recupere su comportamiento.
            // initialPackage se guardo cuando el NPC fue creado/loaded por primera vez.
            if (actor->initialPackage) {
                actor->PutCreatedPackage(actor->initialPackage, false, false, false);
            }
        }
    }

    // HOST: difunde el estado de los NPCs "fijos" cercanos, identificados por FormID.
    static void BroadcastNpcs()
    {
        auto& net = Network::NetworkClient::GetInstance();
        if (!net.IsConnected() || !g_isHost) { g_npcSendState.clear(); return; }
        auto* pl = RE::PlayerCharacter::GetSingleton();
        if (!pl) return;
        auto* cell = pl->GetParentCell();
        if (!cell) return;
        const RE::NiPoint3 myPos = pl->GetPosition();
        const auto claimed = ClaimedFormIds();   // cuerpos de jugador: NO son NPCs
        const auto ahora = std::chrono::steady_clock::now();
        const auto* hp = HealthAV();

        // ---- DANIO que hicieron los otros jugadores a mis NPCs ----
        // Yo soy el host: mi copia del NPC es "la de verdad". Le aplico el danio aqui y la
        // vida nueva viajara a todos en el NpcStateMsg de abajo (campo health).
        for (const auto& d : net.PopNpcDamage()) {
            auto* f = RE::TESForm::GetFormByID(d.formId);
            auto* a = f ? f->As<RE::Actor>() : nullptr;
            if (!a || !hp || a->IsDead(false) || d.amount <= 0.0f || d.amount > 100000.0f) continue;
            a->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, *hp, -d.amount);
            // Normalmente quitar la vida hasta 0 ya lo mata, pero por si acaso (p. ej. el
            // motor aun no lo ha procesado) lo rematamos nosotros.
            if (a->GetActorValue(*hp) <= 0.0f && !a->IsDead(false))
                a->KillImpl(nullptr, d.amount, true, false);
            REX::INFO("[F4MP] NPC {:#x}: -{:.1f} de vida (danio de otro jugador)", d.formId, d.amount);
        }

        int count = 0;
        cell->ForEachReferenceInRange(myPos, 4000.0f, [&](RE::TESObjectREFR* ref) {
            if (count >= 30) return RE::BSContainer::ForEachResult::kStop;   // limite de NPCs
            if (!ref || ref == static_cast<RE::TESObjectREFR*>(pl))
                return RE::BSContainer::ForEachResult::kContinue;
            const uint32_t fid = ref->GetFormID();
            // NPCs creados en partida (FormID >= 0xFF000000: encuentros aleatorios, spawns de
            // scripts...). Su FormID es distinto en cada maquina, asi que mandamos tambien su
            // objeto BASE y el cliente crea uno igual. Solo si la base es "fija" del juego.
            auto* baseObj = ref->GetObjectReference();
            const uint32_t baseId = baseObj ? baseObj->GetFormID() : 0;
            if (fid >= 0xFF000000 && (baseId == 0 || baseId >= 0xFF000000))
                return RE::BSContainer::ForEachResult::kContinue;
            if (claimed.find(fid) != claimed.end())    // es un cuerpo de otro jugador, no un NPC
                return RE::BSContainer::ForEachResult::kContinue;
            auto* actor = ref->As<RE::Actor>();
            if (!actor)                                // solo actores (NPCs/criaturas)
                return RE::BSContainer::ForEachResult::kContinue;

            Network::NpcStateMsg msg{};
            msg.formId = fid;
            const auto p = actor->GetPosition();
            msg.x = p.x; msg.y = p.y; msg.z = p.z;
            msg.angleZ = actor->GetHeading();

            // Velocidad REAL del NPC, medida igual que la del jugador: cuanto se ha
            // desplazado en horizontal desde el envio anterior, dividido por el tiempo.
            // (Solo horizontal: subir/bajar una cuesta no debe cambiar la animacion.)
            float speed = 0.0f;
            auto prev = g_npcSendState.find(fid);
            if (prev != g_npcSendState.end()) {
                const float dt = std::chrono::duration<float>(ahora - prev->second.lastTime).count();
                if (dt > 0.001f && dt < 1.0f) {        // dt absurdo = primer envio o tiron: velocidad 0
                    const float dx = p.x - prev->second.lastPos.x;
                    const float dy = p.y - prev->second.lastPos.y;
                    speed = std::sqrt(dx * dx + dy * dy) / dt;
                }
            }
            g_npcSendState[fid] = NpcSendState{ p, ahora };

            msg.speed = speed;
            msg.isMoving = speed > 10.0f;
            msg.isSneaking = actor->IsSneaking();
            // Muerte: el campo isDead ya existia en el struct, asi que NO hace falta
            // recompilar el servidor (solo reenvia los bytes tal cual).
            msg.isDead = actor->IsDead(false);
            msg.health = hp ? actor->GetActorValue(*hp) : 0.0f;
            // Combate: arma fuera, si esta disparando/recargando y si esta peleando.
            msg.weaponDrawn = actor->GetWeaponMagicDrawn() ? 1 : 0;
            const RE::GUN_STATE g = actor->gunState;
            msg.gun = (g == RE::GUN_STATE::kFire || g == RE::GUN_STATE::kFireSighted) ? 1
                    : (g == RE::GUN_STATE::kReloading) ? 2 : 0;
            msg.inCombat = actor->IsInCombat() ? 1 : 0;
            msg.baseId = baseId;
            net.SendPacket(Network::MessageType::NpcState, &msg, sizeof(msg));
            count++;
            return RE::BSContainer::ForEachResult::kContinue;
        });

        // Olvidar NPCs que llevan >2 s sin difundirse (se alejaron), para que el mapa no
        // crezca sin limite mientras el host recorre el mundo.
        for (auto it = g_npcSendState.begin(); it != g_npcSendState.end();) {
            if (std::chrono::duration<float>(ahora - it->second.lastTime).count() > 2.0f)
                it = g_npcSendState.erase(it);
            else ++it;
        }
    }

    // CLIENTE: conduce los NPCs locales (buscados por FormID) al estado que manda el host.
    static void NpcsSync()
    {
        auto& net = Network::NetworkClient::GetInstance();
        if (!net.IsConnected() || g_isHost) {
            // Dejo de ser cliente (desconectado o ahora soy host): soltar todos los NPCs.
            for (auto& tomado : g_drivenNpcs) ReleaseNpcAnim(tomado.first);
            g_drivenNpcs.clear();
            for (auto& [h, l] : g_npcCopies) DespawnBody(l);   // borrar mis copias
            g_npcCopies.clear();
            g_npcSpawnFor = 0;
            return;
        }

        auto npcs = net.GetRemoteNpcs();
        const auto ahora = std::chrono::steady_clock::now();
        const auto* hp = HealthAV();
        // Los danios a NPCs que mandan otros clientes solo los aplica el host. Yo no lo
        // soy: vacio la cola para que no crezca.
        (void)net.PopNpcDamage();

        // Soltar los NPCs que el host ya no difunde (se alejaron): dejan de estar tomados.
        for (auto it = g_drivenNpcs.begin(); it != g_drivenNpcs.end();) {
            if (npcs.find(it->first) == npcs.end()) {
                ReleaseNpcAnim(it->first);
                it = g_drivenNpcs.erase(it);
            }
            else ++it;
        }
        // Y borrar las copias de NPCs creados en partida que el host ya no manda.
        for (auto it = g_npcCopies.begin(); it != g_npcCopies.end();) {
            if (npcs.find(it->first) == npcs.end()) {
                DespawnBody(it->second);
                REX::INFO("[F4MP] copia {:#x} del NPC {:#x} del host borrada", it->second, it->first);
                it = g_npcCopies.erase(it);
            }
            else ++it;
        }

        // ---- Crear copias de los NPCs creados en partida en el host ----
        // 1) Si hay una creacion en marcha y ya ha pasado un poco, buscar el actor nuevo.
        if (g_npcSpawnFor != 0 &&
            std::chrono::duration<float>(ahora - g_npcSpawnAt).count() > 0.4f) {
            std::unordered_set<uint32_t> usados = ClaimedFormIds();
            for (auto& [h, l] : g_npcCopies) usados.insert(l);
            if (RE::Actor* nuevo = FindNearbyActor(g_npcSpawnBase, usados)) {
                g_npcCopies[g_npcSpawnFor] = nuevo->GetFormID();
                REX::INFO("[F4MP] NPC {:#x} del host -> mi copia {:#x}", g_npcSpawnFor, nuevo->GetFormID());
            } else {
                REX::WARN("[F4MP] no encontre la copia del NPC {:#x} (base {:#x})", g_npcSpawnFor, g_npcSpawnBase);
            }
            g_npcSpawnFor = 0;
        }
        // 2) Si no hay ninguna en marcha, empezar la del primer NPC dinamico sin copia.
        if (g_npcSpawnFor == 0) {
            for (auto& [hfid, st] : npcs) {
                if (hfid < 0xFF000000 || st.isDead || st.baseId == 0 || st.baseId >= 0xFF000000) continue;
                if (g_npcCopies.find(hfid) != g_npcCopies.end()) continue;
                char cmd[64];
                std::snprintf(cmd, sizeof(cmd), "player.placeatme %X 1", st.baseId);
                RE::Console::ExecuteCommand(cmd);
                g_npcSpawnFor = hfid;
                g_npcSpawnBase = st.baseId;
                g_npcSpawnAt = ahora;
                REX::INFO("[F4MP] creando copia del NPC {:#x} del host (base {:#x})", hfid, st.baseId);
                break;
            }
        }

        for (auto& [fid, s] : npcs) {
            // fid = FormID en el HOST (es lo que se manda por red). Para buscarlo en mi
            // juego uso mi FormID (distinto solo en los creados en partida).
            if (fid >= 0xFF000000 && g_npcCopies.find(fid) == g_npcCopies.end()) continue;   // aun sin copia
            auto* form = RE::TESForm::GetFormByID(LocalNpcFid(fid));
            auto* actor = form ? form->As<RE::Actor>() : nullptr;
            if (!actor) continue;                      // este cliente no tiene ese NPC cargado

            // Primera vez que tomamos este NPC: calmar su IA para que no haga lo suyo.
            if (g_drivenNpcs.find(fid) == g_drivenNpcs.end()) {
                actor->InitiateDoNothingPackage();
                actor->StopCombat();
                REX::INFO("[F4MP] NPC {:#x} tomado (conducido por el host)", fid);
            }
            NpcDriveState& st = g_drivenNpcs[fid];     // lo crea si no existia

            // ---- MUERTE (host autoritativo) ----
            // Si el host dice que el NPC esta muerto, lo matamos aqui UNA vez y dejamos de
            // conducirlo: un cadaver lo mueve la fisica (ragdoll). Si siguieramos haciendo
            // SetPosition cada tick, el cuerpo flotaria de pie o temblaria.
            if (s.isDead) {
                if (!st.dead) {
                    st.dead = true;
                    ReleaseNpcAnim(fid);               // quitar bIsSynced antes de morir
                    if (!actor->IsDead(false)) {
                        // KillImpl(atacante, danio, enviarEvento, ragdollInstantaneo):
                        // sin atacante (nullptr) porque lo mato el mundo del host, y con
                        // evento para que el juego haga lo normal (loot, misiones, etc.).
                        actor->KillImpl(nullptr, 0.0f, true, false);
                        REX::INFO("[F4MP] NPC {:#x} muerto (lo mato el host)", fid);
                    }
                }
                continue;                              // a un muerto no se le conduce
            }
            // El host lo tiene VIVO pero aqui esta muerto: lo has matado tu de un golpe
            // (no eres host). Le pedimos al host que le quite toda la vida que le quedaba,
            // para que muera tambien alli y el resto de jugadores lo vea morir.
            if (actor->IsDead(false)) {
                if (!st.dead) {
                    st.dead = true;
                    ReleaseNpcAnim(fid);
                    Network::NpcDamageMsg d{};
                    d.formId = fid;
                    d.amount = (st.hpInit ? st.lastHp : s.health) + 1.0f;
                    net.SendPacket(Network::MessageType::NpcDamage, &d, sizeof(d));
                    REX::INFO("[F4MP] NPC {:#x} muerto aqui: pido al host que lo mate", fid);
                }
                continue;
            }

            // ---- VIDA Y DANIO (cooperativo, host autoritativo) ----
            // Cada tick le ponemos al NPC la vida que dice el host. Si desde el tick anterior
            // ha BAJADO por debajo de esa vida, es que le hemos pegado nosotros: mandamos esa
            // diferencia al host (NpcDamage) y dejamos que sea el host quien la aplique. Asi
            // no se cuenta dos veces ni cada jugador ve una vida distinta.
            if (hp) {
                const float local = actor->GetActorValue(*hp);
                if (st.hpInit && local < st.lastHp - 0.5f) {
                    Network::NpcDamageMsg d{};
                    d.formId = fid;
                    d.amount = st.lastHp - local;
                    net.SendPacket(Network::MessageType::NpcDamage, &d, sizeof(d));
                }
                // Si el host aun no ha aplicado nuestro golpe, durante un instante el NPC
                // recupera la vida; en cuanto el host la baje nos llega la buena.
                SetHealth(actor, *hp, s.health);
                st.lastHp = s.health;
                st.hpInit = true;
            }

            // ---- COMBATE (visual) ----
            // En mi juego el NPC no tiene IA (la apagamos), asi que no desenfunda ni dispara
            // solo. El host nos dice que esta haciendo y lo imitamos con animaciones:
            //  - arma fuera/dentro: DrawWeaponMagicHands, y lo re-afirmamos cada 0,5 s
            //    porque su paquete de "no hacer nada" tiende a guardarla.
            //  - disparo: al EMPEZAR a disparar y luego cada 120 ms mientras siga (armas
            //    automaticas), igual que con los jugadores (PlayAction).
            // Las balas de verdad solo existen en el host; el danio que hacen a un jugador
            // le llega por PlayerDamage.
            {
                const bool quiereArma = s.weaponDrawn != 0;
                if (quiereArma != st.weaponDrawn ||
                    (quiereArma && !actor->GetWeaponMagicDrawn() &&
                     std::chrono::duration<float>(ahora - st.lastDrawFix).count() > 0.5f)) {
                    actor->DrawWeaponMagicHands(quiereArma);
                    st.weaponDrawn = quiereArma;
                    st.lastDrawFix = ahora;
                }
                if (s.gun == 1 && (st.lastGun != 1 ||
                    std::chrono::duration<float>(ahora - st.lastFire).count() > 0.12f)) {
                    PlayAction(actor, static_cast<uint8_t>(Network::PlayerActionType::Fire));
                    st.lastFire = ahora;
                }
                if (s.gun == 2 && st.lastGun != 2)
                    PlayAction(actor, static_cast<uint8_t>(Network::PlayerActionType::Reload));
                st.lastGun = s.gun;
            }

            // ---- PREDICCION entre paquetes ----
            // El host manda ~20 posiciones/s pero nosotros dibujamos ~60 veces/s. Si solo
            // persiguieramos la ultima posicion recibida, el NPC llegaria y se pararia a
            // esperar el siguiente paquete (movimiento a tirones). Solucion: estimar su
            // velocidad comparando los dos ultimos paquetes y, mientras no llega el
            // siguiente, suponer que sigue moviendose igual.
            const RE::NiPoint3 recibida{ s.x, s.y, s.z };
            if (!st.havePos) {
                st.netPos = recibida;
                st.netTime = ahora;
                st.havePos = true;
            } else if (recibida.x != st.netPos.x || recibida.y != st.netPos.y || recibida.z != st.netPos.z) {
                // Posicion distinta = ha llegado un paquete nuevo y el NPC se ha movido.
                const float dtPaquete = std::chrono::duration<float>(ahora - st.netTime).count();
                if (dtPaquete > 0.005f && dtPaquete < 0.5f) {
                    st.vel = RE::NiPoint3{ (recibida.x - st.netPos.x) / dtPaquete,
                                           (recibida.y - st.netPos.y) / dtPaquete,
                                           (recibida.z - st.netPos.z) / dtPaquete };
                } else {
                    st.vel = RE::NiPoint3{};           // hueco raro (lag/teletransporte): no predecir
                }
                st.netPos = recibida;
                st.netTime = ahora;
            }
            // Tiempo desde el ultimo paquete "con movimiento". Si pasa de ~2 intervalos de
            // envio sin cambios, es que el NPC se ha parado: dejamos de predecir.
            const float desdePaquete = std::chrono::duration<float>(ahora - st.netTime).count();
            if (desdePaquete > 0.12f) st.vel = RE::NiPoint3{};
            // Predecimos como mucho 60 ms hacia delante: si el NPC frena de golpe, lo que
            // nos pasamos de largo es minimo (unas pocas unidades).
            const float adelanto = std::min<float>(desdePaquete, 0.06f);

            // Conducir posicion (interpolada suave) + heading, como los cuerpos de jugador.
            const RE::NiPoint3 objetivo{ recibida.x + st.vel.x * adelanto,
                                         recibida.y + st.vel.y * adelanto,
                                         recibida.z + st.vel.z * adelanto };
            const RE::NiPoint3 actual = actor->GetPosition();
            const RE::NiPoint3 delta = objetivo - actual;
            const float dist = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
            if (dist > 1500.0f) {
                actor->SetPosition(objetivo, true);
            } else {
                const float alpha = 0.35f;
                actor->SetPosition(RE::NiPoint3{ actual.x + delta.x * alpha,
                                                 actual.y + delta.y * alpha,
                                                 actual.z + delta.z * alpha }, true);
            }
            actor->SetHeading(s.angleZ);

            // ---- ANIMACION (el mismo truco que los cuerpos de jugador) ----
            // Movemos al NPC con SetPosition, asi que para el motor "no se mueve" y su
            // grafo de animacion pondria Speed a 0 (se deslizaria tieso). Con bIsSynced
            // CADA tick el grafo respeta la Speed que le fijamos nosotros.
            const float rawSpeed = (s.speed > 0.0f && s.speed < 1000.0f) ? s.speed : 0.0f;
            // Suavizado: la velocidad medida en el host salta de un envio a otro. Mezclamos
            // 85% del valor anterior + 15% del nuevo para que no vibre.
            st.smoothSpeed = st.smoothSpeed * 0.85f + rawSpeed * 0.15f;

            actor->SetGraphVariableBool("bIsSynced", true);
            actor->SetGraphVariableFloat("Speed", st.smoothSpeed);
            // Direction = hacia donde se mueve respecto a donde mira. 0 = hacia delante.
            // Los NPCs casi siempre andan de frente, y asi no hay que tocar el struct de red.
            actor->SetGraphVariableFloat("Direction", 0.0f);

            // HISTERESIS: umbral distinto para arrancar y para parar. Con un unico umbral,
            // una velocidad que ronde ese valor dispararia moveStart/moveStop sin parar.
            const bool wantMoving = st.moving    ? (st.smoothSpeed >   8.0f) : (st.smoothSpeed >  30.0f);
            const bool wantSprint = st.sprinting ? (st.smoothSpeed > 250.0f) : (st.smoothSpeed > 340.0f);
            actor->SetGraphVariableBool("IsSprinting", wantSprint);

            // Sigilo: variable cada tick + estado re-afirmado + evento solo al cambiar.
            actor->SetGraphVariableBool("IsSneaking", s.isSneaking);
            actor->SetGraphVariableBool("bIsSneaking", s.isSneaking);
            actor->forceSneak = s.isSneaking ? 1 : 0;  // que su IA no lo levante (ver cuerpos de jugador)
            if (actor->IsSneaking() != s.isSneaking) actor->SetSneaking(s.isSneaking);

            if (!st.animInit) {
                // Primer tick: solo anotamos el estado, sin eventos. El NPC ya esta en la
                // pose que le dejo su propia IA; no queremos mandarle un evento de mas.
                st.moving = wantMoving;
                st.sprinting = wantSprint;
                st.sneaking = s.isSneaking;
                st.animInit = true;
            } else {
                // Los eventos se mandan SOLO en la transicion (si se mandaran cada tick,
                // la animacion se reiniciaria continuamente y no avanzaria).
                if (wantMoving != st.moving) {
                    actor->NotifyAnimationGraphImpl(wantMoving ? "moveStart" : "moveStop");
                    st.moving = wantMoving;
                }
                if (wantSprint != st.sprinting) {
                    actor->NotifyAnimationGraphImpl(wantSprint ? "SprintStart" : "SprintStop");
                    st.sprinting = wantSprint;
                }
                if (s.isSneaking != st.sneaking) {
                    actor->NotifyAnimationGraphImpl(s.isSneaking ? "SneakStart" : "SneakStop");
                    st.sneaking = s.isSneaking;
                }
            }

            // Diagnostico (cada 2 s, UN solo NPC que se este moviendo): compara la Speed que
            // manda el host con la que tiene de verdad el grafo. Si "grafo" sale ~0 mientras
            // "host" es alta, el motor nos la esta pisando y la animacion no arrancara.
            static std::chrono::steady_clock::time_point lastLog{};
            if (rawSpeed > 30.0f && std::chrono::duration<float>(ahora - lastLog).count() > 2.0f) {
                lastLog = ahora;
                float gSpeed = -1.0f;
                const bool tieneSpeed = actor->GetGraphVariableImplFloat("Speed", gSpeed);
                REX::INFO("[F4MP] NPC {:#x} | host={:.0f} suave={:.0f} grafo={:.1f} (existe={}) | moving={} | conducidos={}",
                    fid, rawSpeed, st.smoothSpeed, gSpeed, tieneSpeed, st.moving, g_drivenNpcs.size());
            }
        }
    }

    static void SpawnDummy()
    {
        // 1. Spawnear via consola (funciona de forma fiable).
        REX::INFO("[F4MP] spawn: placeatme");
        RE::Console::ExecuteCommand("player.placeatme 7 1");

        // 2. El spawn es asincrono: esperar un poco y, en el hilo principal,
        //    localizar el actor y moverlo a un lado (prueba de spawn+find+move).
        std::thread([]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            F4SE::GetTaskInterface()->AddTask([]() {
                RE::Actor* actor = FindNearbyActor(kDummyBase, {});
                if (!actor) { REX::WARN("[F4MP] spawn: no encontre el actor spawneado"); return; }

                auto* pl = RE::PlayerCharacter::GetSingleton();
                RE::NiPoint3 target = pl ? pl->GetPosition() : RE::NiPoint3{};
                target.x += 300.0f;  // moverlo 300 unidades a un lado
                actor->SetPosition(target, true);
                REX::INFO("[F4MP] spawn: actor {:#x} encontrado y movido", actor->GetFormID());
            });
        }).detach();
    }

    // ---- Pagina del menu (la dibuja el framework) ----
    static void __stdcall RenderMenu()
    {
        auto& net = Network::NetworkClient::GetInstance();

        if (auto* player = RE::PlayerCharacter::GetSingleton()) {
            const auto pos = player->GetPosition();
            ImGuiMCP::Text("Tu posicion:  x=%.0f  y=%.0f  z=%.0f", pos.x, pos.y, pos.z);
        }

        ImGuiMCP::Separator();

        ImGuiMCP::InputText("Nombre", g_playerName, sizeof(g_playerName));
        ImGuiMCP::InputText("Servidor", g_serverAddr, sizeof(g_serverAddr));
        ImGuiMCP::InputInt("Puerto", &g_serverPort);

        if (net.IsConnected()) {
            ImGuiMCP::Text("Estado: CONECTADO (ID %u)", net.GetPlayerId());
            if (ImGuiMCP::Button("Desconectar")) {
                net.Disconnect();
            }

            ImGuiMCP::Separator();
            auto remotos = net.GetRemotePlayers();
            ImGuiMCP::Text("Jugadores remotos: %d", (int)remotos.size());
            for (const auto& [id, p] : remotos) {
                ImGuiMCP::Text("  #%u  x=%.0f y=%.0f z=%.0f", id, p.x, p.y, p.z);
            }

            // Rol host/cliente para la sincronizacion de NPCs.
            ImGuiMCP::Separator();
            ImGuiMCP::Text("Rol NPCs: %s", g_isHost ? "HOST (difundo NPCs)" : "cliente (recibo NPCs)");
            if (ImGuiMCP::Button(g_isHost ? "Dejar de ser host" : "Ser host de NPCs")) {
                g_isHost = !g_isHost;
            }
            if (!g_isHost) {
                ImGuiMCP::Text("NPCs conducidos: %d", (int)net.GetRemoteNpcs().size());
            }
            // Host dedicado invisible: no enviar mi jugador (no aparezco ante los demas).
            ImGuiMCP::Text("Visibilidad: %s", g_hideSelf ? "OCULTO (host dedicado)" : "visible");
            if (ImGuiMCP::Button(g_hideSelf ? "Aparecer (jugador normal)" : "No aparecer (host dedicado)")) {
                g_hideSelf = !g_hideSelf;
            }
        } else {
            ImGuiMCP::Text("Estado: desconectado");
            if (ImGuiMCP::Button("Conectar")) {
                net.SetPlayerName(g_playerName);
                net.Connect(g_serverAddr, static_cast<uint16_t>(g_serverPort));
            }
        }

        ImGuiMCP::Separator();
        if (ImGuiMCP::Button("Spawn dummy (test)")) {
            // Ejecutar en el hilo principal del juego (mas seguro para Papyrus).
            F4SE::GetTaskInterface()->AddTask([]() { SpawnDummy(); });
        }
    }

    // ---- HUD: marcador flotante sobre cada jugador remoto (mundo -> pantalla) ----
    static void __stdcall RenderHud()
    {
        auto& net = Network::NetworkClient::GetInstance();
        if (!net.IsConnected()) return;

        auto* local = RE::PlayerCharacter::GetSingleton();
        if (!local) return;
        const RE::NiPoint3 myPos = local->GetPosition();

        auto* io = ImGuiMCP::GetIO();
        if (!io) return;
        const float W = io->DisplaySize.x;
        const float H = io->DisplaySize.y;

        ImGuiMCP::ImDrawList* dl = ImGuiMCP::GetForegroundDrawList();
        if (!dl) return;

        // Etiqueta LIMPIA: solo el nombre y la distancia, en una "pastilla" semitransparente
        // flotando sobre la cabeza. (Antes habia una linea verde de pies a cabeza que
        // atravesaba al jugador: era un marcador de pruebas de cuando aun no habia cuerpos.)
        auto remotos = net.GetRemotePlayers();
        for (const auto& [id, p] : remotos) {
            const float dx = p.x - myPos.x, dy = p.y - myPos.y, dz = p.z - myPos.z;
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz) / 100.0f;  // ~metros
            if (dist > 150.0f) continue;               // muy lejos: no estorbar

            // Un poco por encima de la cabeza (~135 unidades del suelo).
            RE::NiPoint3 sobreCabeza{ p.x, p.y, p.z + 135.0f };
            RE::NiPoint3 s = RE::HUDMenuUtils::WorldPtToScreenPt3(sobreCabeza);
            if (s.z <= 0.0f) continue;                 // detras de la camara
            if (s.x < 0.0f || s.x > 1.0f || s.y < 0.0f || s.y > 1.0f) continue;
            const float x = s.x * W, y = (1.0f - s.y) * H;

            // Se va desvaneciendo con la distancia (opaco de cerca, tenue a 150 m).
            const float t = std::clamp(1.0f - (dist - 20.0f) / 130.0f, 0.35f, 1.0f);
            const auto alpha = static_cast<ImGuiMCP::ImU32>(t * 255.0f);
            const ImGuiMCP::ImU32 colTexto = (alpha << 24) | 0x00FFFFFFu;               // blanco
            const ImGuiMCP::ImU32 colFondo = (static_cast<ImGuiMCP::ImU32>(t * 140.0f) << 24); // negro

            char label[64];
            snprintf(label, sizeof(label), "Jugador %u  %.0f m", id, dist);
            ImGuiMCP::ImVec2 tam{};
            ImGuiMCP::CalcTextSize(&tam, label, nullptr, false, -1.0f);
            const float px = 6.0f, py = 2.0f;          // margen de la pastilla
            const ImGuiMCP::ImVec2 a(x - tam.x * 0.5f - px, y - tam.y - py);
            const ImGuiMCP::ImVec2 b(x + tam.x * 0.5f + px, y + py);
            ImGuiMCP::ImDrawListManager::AddRectFilled(dl, a, b, colFondo, 6.0f, 0);
            ImGuiMCP::ImDrawListManager::AddText(dl, ImGuiMCP::ImVec2(a.x + px, a.y + py), colTexto, label);
        }
    }

    static void RegisterMenu()
    {
        if (!F4SEMenuFramework::IsInstalled()) {
            REX::INFO("[F4MP] F4SE Menu Framework NO instalado: menu no disponible");
            return;
        }
        F4SEMenuFramework::SetSection("F4MP");
        F4SEMenuFramework::AddSectionItem("Menu", RenderMenu);
        F4SEMenuFramework::AddHudElement(RenderHud);
        REX::INFO("[F4MP] menu + HUD registrados");
    }

    static void OnMessage(F4SE::MessagingInterface::Message* a_msg)
    {
        if (!a_msg) return;

        if (a_msg->type == F4SE::MessagingInterface::kPostLoad ||
            a_msg->type == F4SE::MessagingInterface::kPostPostLoad) {
            RegisterMenu();
        }

        if (a_msg->type == F4SE::MessagingInterface::kGameDataReady) {
            if (!g_netThreadStarted.exchange(true)) {
                // Escuchar los golpes del juego (para el danio NPC -> jugador remoto).
                if (auto* src = RE::TESHitEvent::GetEventSource()) src->RegisterSink(&g_hitSink);
                // Escuchar los cambios de inventario (objetos cogidos, cofres...).
                if (auto* src = RE::TESContainerChangedEvent::GetEventSource()) src->RegisterSink(&g_containerSink);
                // Escuchar las activaciones (puertas).
                if (auto* src = RE::TESActivateEvent::GetEventSource()) src->RegisterSink(&g_activateSink);
                Network::NetworkClient::GetInstance().Initialize();
                std::thread(NetThread).detach();
                REX::INFO("[F4MP] red inicializada, hilo de red en marcha");
            }
        }
    }
}

F4SE_PLUGIN_LOAD(const F4SE::LoadInterface* a_f4se)
{
    F4SE::Init(a_f4se);
    REX::INFO("[F4MP] Plugin cargado (CommonLibF4)");

    F4SE::GetMessagingInterface()->RegisterListener(F4MP::OnMessage);
    return true;
}

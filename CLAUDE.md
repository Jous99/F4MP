# F4MP — Fallout 4 Multiplayer · contexto para Claude Code

Idioma: español. El autor (Jous) está aprendiendo a programar: explica el porqué, ve incremental,
un cambio a la vez cuando haya que depurar en el juego.

## Qué es
Mod multijugador para Fallout 4 (Next-Gen/Anniversary), reescrito desde el F4MP original de 2021.
Meta doble: co-op y, a futuro, mundo libre tipo NV:MP.

## Estructura del repo (rutas RELATIVAS; el autor tiene varios clones y sincroniza por git)
- `client-ng/` → CLIENTE ACTIVO (plugin F4SE + CommonLibF4, build con xmake). CommonLibF4 = submódulo en `client-ng/lib/commonlibf4`.
- `client/` → cliente VIEJO, en desuso. Ignóralo.
- `server/` → servidor dedicado (cmake + Ninja). Deps en `third_party/win-x64`. Hay Dockerfile (7779/udp).
- `tools/simulator/`, `docs/ROADMAP.md`, `CHECKLIST.md`, `.github/workflows/` (protegidos).
- La WEB es un repo APARTE (no está aquí).

## Arquitectura (clave)
- El SERVIDOR es solo un RELAY de red (GameNetworkingSockets/UDP 7779). NO tiene motor de juego: no simula nada, solo reenvía mensajes.
- El CLIENTE es el plugin dentro del Fallout de cada jugador: habla con el juego (CommonLibF4) y con la red.
- NPCs/combate/misiones son HOST-AUTORITATIVOS: un cliente (host) es la "verdad" y difunde el estado; los demás lo reproducen.
- Datos de juego (mundo, NPCs) viven en el Fallout de cada jugador → todos con MISMA versión + MISMOS mods (para que los FormID coincidan).

## Flujo de trabajo / build
- `build_client.bat` (xmake) y `build_server.bat` (cmake). OJO: su "[OK]/Desplegado: SI" ENGAÑA si hubo `error C...`.
- Al cambiar un struct de red, recompilar cliente Y servidor (structs DUPLICADOS a mano en NetworkClient.h y GameServer.h: mantenlos idénticos).
- Tras compilar hay que REINICIAR Fallout (F4SE carga el DLL al arrancar). Las dos máquinas deben correr el mismo build.

## Estado actual
JUGABLE — animación de jugadores remotos (en `BodiesSync()`, main.cpp):
- Cuerpo por jugador (`placeatme 7`), IA calmada (InitiateDoNothingPackage + StopCombat), borrado por API.
- Movimiento: SetPosition interpolado (delta*0.35/tick). Teletransporte si dist>1500.
- LA CLAVE de la animación: `SetGraphVariableBool("bIsSynced", true)` cada tick → el grafo respeta el Speed que fijamos.
- Cubierto: andar/correr/sprint, agacharse, arma en mano, saltar. Envío a 60/s. Desconexión limpia (mensaje Disconnect).
- Pendiente de pulir (no bloqueante): agacharse asimétrico entre máquinas (posible ajuste mantener-vs-alternar sigilo).

EN CURSO — sync de NPCs (host autoritativo), pasos 1–3 hechos:
- `NpcStateMsg` (FormID, pos, heading…); el servidor lo reenvía. Toggle de host + toggle "host dedicado invisible" (`g_hideSelf`).
- El host difunde NPCs cercanos por FormID (<0xFF000000, tope 30); el cliente CONDUCE su NPC local por FormID (sin spawnear copias → evita duplicados).
- Falta: animación de NPCs (reusar bIsSynced), vida/muerte, soltar IA al salir de rango, área de interés, que el server acepte NPC solo del host.

## Gotchas API CommonLibF4 (no redescubrir)
- Usa `NotifyAnimationGraphImpl(BSFixedString)` (NO existe `NotifyAnimationGraph`).
- `std::min<float>/std::max<float>` (macro min/max de <windows.h>).
- NO llamar `UpdateActor3DPosition()` cada frame (reinicia la animación); orientar con `SetHeading`.
- Char controller: `actor->currentProcess->middleHigh->charController`. Heading: `actor->GetHeading()`.

## Lo que YA se probó y NO funciona
- Fijar Speed SIN bIsSynced (el motor lo pone a 0). `Actor::Move` (mueve en espacio local → "siempre adelante"). `SetLinearVelocityImpl` (a trompicones).

## Próximos pasos (docs/ROADMAP.md)
1. NPCs: animación → vida/muerte. 2. Apariencia por jugador. 3. Equipo/arma → combate. 4. Misiones (SetStage) + host dedicado. 5. Autoconnect + launcher.
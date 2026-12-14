# F4MP — Fallout 4 Multiplayer · contexto para Claude Code

Léelo entero antes de tocar nada. Resume el proyecto y lo aprendido hasta el 14/12/2026.

## Cómo trabajar con Jose (el autor)
- **Idioma: español.** Jose está aprendiendo a programar: explica el **porqué**, ve incremental, un cambio a la vez cuando haya que depurar en el juego.
- **Commit y push automáticos** después de cada cambio, un commit por tema, mensaje en español.
- Cada sincronización nueva o cambiada → **actualizar `docs/SYNC_ROADMAP.md`** en el mismo commit.
- **Nunca borrar releases** (ni en GitHub ni en joustech).
- No subir nunca `paquete_pc_pequeno.zip` ni `zifczvuF` (restos en la raíz, sin seguimiento).

## Qué es
Mod multijugador **cooperativo** para Fallout 4 (Next-Gen), reescrito desde el F4MP original de 2021 (que era Unlicense).
Licencia actual: **GPL-3.0-or-later + `EXCEPTIONS`** (Modding + Linking). Es obligatorio porque CommonLibF4 (GPL-3.0) se enlaza estáticamente.

## Estructura del repo
- `client-ng/` → **cliente activo**: plugin F4SE con CommonLibF4 (submódulo en `client-ng/lib/commonlibf4`), build con xmake. Casi todo está en `client-ng/src/main.cpp`. La red está en `client-ng/src/network/NetworkClient.{h,cpp}`.
- `client/` → cliente viejo, en desuso. Ignóralo.
- `server/` → servidor dedicado (cmake + Ninja). Las dependencias están en `third_party/win-x64`. Hay Dockerfile (7779/udp).
- `docs/SYNC_ROADMAP.md` (estado de cada sincronización), `docs/ROADMAP.md`, `docs/DOWNGRADE.md`, `docs/logo/`.
- La web y el **launcher** son repos aparte (ver más abajo).

## Arquitectura
- El **servidor es solo un relay** (GameNetworkingSockets, UDP 7779). No tiene motor de juego, solo reenvía mensajes.
- El **cliente** es el plugin dentro del Fallout de cada jugador. Habla con el juego (CommonLibF4) y con la red.
- **Host autoritativo** para NPCs, misiones, hora y clima: un cliente marcado como host en el menú es "la verdad" y difunde el estado; los demás lo reproducen. Los cambios que hace un jugador (objetos cogidos, cofres, puertas) los manda quien los hace.
- La identidad común entre máquinas es el **FormID**. Todos necesitan la misma versión del juego y los mismos mods. Los FormID ≥ `0xFF000000` son dinámicos (distintos en cada máquina).
- Los **structs de red están duplicados a mano** en `client-ng/src/network/NetworkClient.h` y `server/src/Network/GameServer.h`, y tienen que ser idénticos. Si cambias uno, hay que **recompilar cliente Y servidor**.

### Tipos de mensaje (`MessageType`)
| Nº | Mensaje | Quién lo manda | Para qué |
|---|---|---|---|
| 1–4 | Conexión / Disconnect | — | Handshake y salida limpia |
| 10 | PlayerPosition | cada jugador | Posición, velocidad, sigilo, salto, arma fuera (60/s) |
| 13 | PlayerAppearance | cada jugador | Apariencia (aún no se aplica) |
| 14 | PlayerEquipment | cada jugador | Ropa + arma principal con sus mods (OMODs) |
| 15 | WorldState | host | Hora y clima (1/s) |
| 16 | PlayerAction | cada jugador | Disparo / recarga (animación) |
| 17 | NpcDamage | no-host | Daño que hizo a un NPC → el host lo aplica |
| 18 | PlayerDamage | quien ve el golpe | Daño de un NPC al cuerpo de un jugador → solo a ese jugador |
| 19 | WorldItem | quien lo hace | Objeto cogido del mundo / sacar-meter en contenedor |
| 20 | ChatMessage | cada jugador | Chat |
| 21 | QuestStage | host | Etapa de misión → `SetStage` solo hacia delante |
| 22 | DoorState | quien la usa | Puerta abierta/cerrada y cerradura |
| 50 | NpcState | host | Estado de cada NPC: pos, anim, muerte, vida, combate, `baseId` |

Siguiente número libre: **23**.

### Diseño de los cuerpos de jugador (marionetas)
- Cada jugador remoto es un actor creado con `placeatme 7` (copia de la base del jugador). Se conduce en `BodiesSync()`.
- Animación: la clave es `SetGraphVariableBool("bIsSynced", true)` en cada tick, para que el grafo respete el `Speed` que le fijamos. El agacharse usa `actor->forceSneak`. El salto usa eventos de despegue y aterrizaje.
- **Modo cooperativo (decisión de Jose): sin PvP ni fuego amigo.** `MakePuppet()` deja al cuerpo sin hostilidad:
  - activa `kAttackingDisabled` y `kCastingDisabled`;
  - borra `kAngryWithPlayer` y `kAttackOnSight`;
  - pone agresividad y ayuda a 0;
  - llama a `StopCombat` si entra en combate.
- El cuerpo es inmortal en tu juego: se le devuelve la vida cada tick. Si quien le pegó fue un NPC (`TESHitEvent`), esa vida se le manda al jugador real (`PlayerDamage`).

### NPCs (host autoritativo)
- El host difunde los NPCs cercanos (radio 4000, máximo 30) unas 20 veces por segundo. El cliente apaga la IA de su copia (`InitiateDoNothingPackage`) y la conduce con predicción entre paquetes.
- Los NPCs creados en partida (FormID dinámico) se copian así: el cliente hace `placeatme` de su `baseId` y empareja el FormID del host con el suyo en `g_npcCopies`.

## Build, scripts e instalación
- `build_client.bat [nopause]`:
  - compila con xmake y despliega el DLL;
  - guarda el log en `client-ng/build/ultimo_build.log`;
  - detecta `error C`/`LNK` con Select-String y devuelve el código en `F4MP_EXIT`.
- `build_server.bat` (cmake).
- `actualizar.bat` (para el segundo PC):
  - comprueba que el juego está cerrado y que no hay cambios locales;
  - hace `git pull --ff-only` y actualiza el submódulo;
  - llama a `build_client.bat nopause` y avisa si cambió `server/`.
- `instalar_dependencias.bat`: instala con winget Git, xmake y VS 2022 BuildTools (VCTools).
- Después de compilar hay que **reiniciar Fallout** (F4SE carga el DLL al arrancar). Las dos máquinas deben llevar el mismo build.
- El PC principal **no tiene xmake**: no se compila ahí. Compila el CI o el PC pequeño.

## CI y releases
- **Único workflow: `.github/workflows/prerelease.yml`** ("Release F4MP (pre-alfa)"):
  - se lanza en cada push a main que toque `client-ng/**` (salvo .md), `server/**` o `third_party/**`, o a mano;
  - publica una release **normal** `prealpha-<run_number>` con los zips de cliente y servidor y `F4MP-Launcher.exe` (clona el repo del launcher);
  - el changelog sale de los commits desde la `prealpha-*` anterior;
  - la publica en **GitHub (Jous99/f4mp) y en joustech** (API de Gitea) con el secreto **`JOUSTECH_TOKEN`**.
- **Problema del espejo:** git.joustech.space hace push-mirror a GitHub y borraba las etiquetas que solo existían en GitHub, así que las releases quedaban en borrador. Por eso el workflow crea la etiqueta también en joustech. prealpha-2 y prealpha-4 se quedaron en borrador.
- Las ediciones de workflows **se bloquean en el PC de Jose** (control de permisos con tokens): pásale el archivo y que lo suba él.

## Launcher (repo aparte)
- Repo: `https://git.joustech.space/F4MP/launcher.git`, clonado en `C:\Users\Jous99\Documents\GIT\launcher`.
- WinForms en C# 5 (.NET Framework 4.8). `build.bat` (necesita **CRLF**) usa el csc.exe de Windows.
- Estética de terminal verde estilo Pip-Boy, logo propio (nada de Bethesda).
- Lee las releases de GitHub, instala `F4MP-Client*.zip` en `Data\F4SE\Plugins` y arranca con `f4se_loader.exe`.
- Se **autoactualiza**: compara su SHA-256 con el digest de `F4MP-Launcher.exe` de la última release, renombra el exe a `.old` y se reinicia.

## CDN (cdn.joustech.space)
- Servidor de Jose: ZimaOS con aaPanel (nginx en Docker). Sitio estático en `/www/wwwroot/cdn.joustech.space`.
- `sync_cdn.py` (en `/www/wwwroot/cdn-tools/`) corre con un **cron de aaPanel cada 5 min**.
- Baja de GitHub los `F4MP-Client*.zip` de cada `prealpha-*` a `/prealpha/<tag>/` y escribe `prealpha/latest.json` e `index.json` (url, tamaño, sha256).
- Nunca borra versiones.
- Solo para builds del mod y el launcher. **Nunca archivos de Fallout 4** (no se pueden redistribuir).

## Versión del juego y PCs
- Versión objetivo: **Fallout 4 1.11.221 + F4SE 0.7.8 + `version-1-11-221-0.bin`** (Address Library). Si Steam la sube a 1.11.240, hay que bajarla con `fo4downgrader.exe` (ver `docs/DOWNGRADE.md`). Si las versiones no coinciden, sale el aviso de Address Library.
- **PC principal "Jous"** (usuario Jous99):
  - repo en `C:\Users\Jous99\Documents\GIT\F4MP`;
  - juego en `D:\SteamLibrary\steamapps\common\Fallout 4`;
  - logs en `Documentos\My Games\Fallout4\F4SE`.
- **PC pequeño "DESKTOP-VUN0F9R"** (usuario Jous):
  - repo en `C:\Users\Jous\Documents\GIT\F4MP`;
  - juego en `C:\Program Files (x86)\Steam\...`;
  - tiene Steam con actualización automática.
- **Smart App Control** de Windows bloqueaba el DLL (error "Imagen incorrecta" 0xc0e90002). Hay que desactivarlo.

## Trampas conocidas (no redescubrir)
- **Variable `RC` en .bat:** CMake la lee como compilador de recursos ("CMAKE_RC_COMPILER: 1"). Por eso se llama `F4MP_EXIT`.
- **`std::max(a, b)` / `std::min(a, b)` no compilan** por las macros de `<windows.h>`. Usa `(std::max)(a, b)` o `std::max<float>(a, b)`.
- `findstr` no lee logs UTF-16 y dio un "[OK]" falso. Por eso se usa Select-String.
- `NotifyAnimationGraphImpl(BSFixedString)` (no existe `NotifyAnimationGraph`).
- No llamar a `UpdateActor3DPosition()` cada frame, porque reinicia la animación. Para orientar, usa `SetHeading`.
- **Probado y que NO funciona:**
  - fijar `Speed` sin `bIsSynced` (el motor lo pone a 0);
  - `Actor::Move` (siempre "adelante");
  - `SetLinearVelocityImpl` (a trompicones).
- `SendMessageToClient` del servidor coge `m_clientsMutex`: suelta el lock antes de llamarlo.
- No hay `SetHealth`: la vida actual = máxima − daño. Para subir, `RestoreActorValue`; para bajar, `ModActorValue(kDamage, -x)`.
- Eventos del juego usados (registrados en `kGameDataReady`): `TESHitEvent`, `TESContainerChangedEvent` y `TESActivateEvent`.

## Estado y siguientes pasos
El estado detallado está en **`docs/SYNC_ROADMAP.md`**. Resumen a 14/12/2026:
- **Probado y funcionando:** movimiento, animación, agacharse y salto. El disparo se ve bien.
- **Hecho, falta probar en juego:**
  - ropa y arma con mods, etiqueta de nombre;
  - hora y clima;
  - vida, daño y muerte (NPCs y jugadores);
  - cuerpo marioneta;
  - objetos y contenedores, puertas, misiones;
  - NPCs en combate y NPCs dinámicos.
- **Pendiente:**
  - soltar objetos al suelo;
  - conservar los mods de los objetos movidos;
  - apariencia por jugador (requiere una base de NPC por jugador);
  - devolver la IA al NPC al salir de rango;
  - NPCs con base temporal (listas de nivel);
  - diálogos y escenas;
  - asentamientos.

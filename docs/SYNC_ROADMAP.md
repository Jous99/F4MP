# F4MP — Roadmap de sincronización

Qué se sincroniza entre jugadores y en qué estado está cada cosa. Se actualiza en cada commit
que añade o cambia una sincronización. El plan general del proyecto está en [`ROADMAP.md`](ROADMAP.md).

**Leyenda:** ✅ hecho y probado · 🧪 hecho, falta probar en el juego · 🟡 en curso · ⬜ pendiente

**¿Recompilar el servidor?** Solo cuando un paso añade un **mensaje de red nuevo** o cambia uno existente.
Lo indica la columna *Servidor*.

## Jugadores

| Sincronización | Estado | Servidor | Notas |
|---|---|---|---|
| Posición y orientación | ✅ | — | 60 envíos/s, interpolado. |
| Andar / correr / sprint | ✅ | — | `bIsSynced` + `Speed`. |
| Saltar | ✅ | — | Evento de despegue + aterrizaje, seguro de 2 s. |
| Agacharse | ✅ | — | `forceSneak` para que la IA no levante el cuerpo. |
| Arma en mano (postura) | ✅ | — | `DrawWeaponMagicHands`. |
| Ropa equipada | 🧪 | **Sí** | Mensaje `PlayerEquipment` (14). Parece que funciona; revisar más adelante. |
| Arma en la mano | 🧪 | **Sí** | Arma principal aparte, **con sus mods (OMODs)**: antes se veía la versión "de fábrica". Se equipa bloqueada para que la IA no la cambie. |
| Apariencia (cara, pelo, sexo) | ⬜ | — | Difícil: el cuerpo usa la base del jugador local (0x7). Hay que crear un NPC base por jugador. |
| Disparos / recarga (animación) | 🧪 | **Sí** | Mensaje `PlayerAction` (16). Se detecta con `gunState` y el cuerpo recibe el evento de animación. Primera versión: el log dice qué evento acepta el juego. Aún **sin bala ni daño real**. |
| Vida, daño y muerte de jugadores | 🧪 | **Sí** | **Modo cooperativo**: sin PvP ni fuego amigo. El cuerpo de otro jugador es inmortal en tu juego (se le devuelve la vida cada tick). Si quien le pegó fue un NPC (lo detecta `TESHitEvent`), esa vida se le manda al jugador con `PlayerDamage` (18) y la pierde en su juego (puede morir). |
| Cuerpo = marioneta (sin IA hostil) | 🧪 | — | El cuerpo no ataca ni se enfada: `kAttackingDisabled`, agresividad 0, `StopCombat` cada tick. Si aun así te golpea, se te devuelve la vida. |
| Nombre sobre la cabeza | 🧪 | — | Etiqueta limpia (nombre + distancia), sin la línea verde; se desvanece con la distancia y desaparece a >150 m. |

## NPCs (host autoritativo)

| Sincronización | Estado | Servidor | Notas |
|---|---|---|---|
| Posición y orientación | ✅ | — | Por FormID, sin duplicados. |
| Animación (andar/correr/sigilo) | ✅ | — | |
| Muerte | 🧪 | — | `isDead` en `NpcState` (commit `0f37ef5`). |
| Vida y daño | 🧪 | **Sí** | `NpcState` lleva la vida del host (`health`). Si un no-host hiere a un NPC, manda la diferencia al host con `NpcDamage` (17) y el host la aplica; si lo mata de un golpe, el host también lo mata. |
| Combate visual (arma fuera, disparos, recargas) | 🧪 | **Sí** | `NpcState` lleva `weaponDrawn`, `gun` e `inCombat`. En los clientes el NPC desenfunda y reproduce los disparos/recargas del host. Las balas reales solo existen en el host. |
| El jugador remoto como objetivo | 🧪 | — | En el host, los NPCs atacan al cuerpo del jugador remoto como a cualquier jugador; el daño le llega por `PlayerDamage`. |
| Loot de cadáveres | 🧪 | — | Cubierto por la sincronización de contenedores (`WorldItem`). |
| Diálogos y escenas | ⬜ | Sí | Cada jugador habla con su copia del NPC; las consecuencias llegan por las misiones. Sincronizar el audio/subtítulos es para más adelante. |
| Devolver la IA al salir de rango | 🧪 | — | Se suelta la animación y `forceSneak`, y se restaura el paquete de IA original (`initialPackage` vía `PutCreatedPackage`). Falta probar en el juego. |
| NPCs creados en partida (FormID ≥ 0xFF000000) | 🧪 | **Sí** | `NpcState` lleva `baseId`. Los clientes crean una copia (`placeatme` de la base) y emparejan el FormID del host con el suyo; la borran cuando el host deja de mandarlo. Falta: NPCs cuya base también es temporal (algunos niveles/plantillas). |

## Mundo

| Sincronización | Estado | Servidor | Notas |
|---|---|---|---|
| Hora del día | 🧪 | **Sí** | El host manda la hora cada segundo; los demás se ajustan si difiere más de ~3 min. |
| Clima | 🧪 | **Sí** | El host manda su clima; los demás lo fuerzan. Al dejar de recibir, vuelve el clima normal. |
| Misiones (etapas) | 🧪 | **Sí** | Mensaje `QuestStage` (21). El host revisa sus misiones cada segundo y manda las que cambian (y todas cada 15 s, para quien entra tarde). Los demás hacen `SetStage` solo hacia delante. Solo misiones con tipo (principal, facciones, secundarias, DLC), no las internas. |
| Puertas (abiertas/cerradas/cerraduras) | 🧪 | **Sí** | Mensaje `DoorState` (22). Cuando usas una puerta se vigila 10 s y se manda cada cambio (abierta y con llave), así también cuenta abrirla con la ganzúa. Los demás hacen `SetOpenState` y `SetLocked`. |
| Contenedores y objetos recogidos | 🧪 | **Sí** | Mensaje `WorldItem` (19), lo manda quien hace el cambio (no solo el host). Objeto cogido del mundo → los demás lo ocultan. Sacar/meter en un cofre o cadáver → los demás hacen lo mismo en su copia. Soltar al suelo → los demás crean una copia en ese sitio con el stack completo (`placeatme` + mover); como su FormID es temporal, se identifica por (jugador que lo soltó, su FormID) y recogerlo lo quita también en los demás. Falta: conservar los mods del objeto movido (OMODs). |
| Asentamientos / construcción | ⬜ | Sí | Lo más complejo; al final. |

## Orden de trabajo

1. ✅/🧪 Ropa y armas
2. 🧪 Hora y clima
3. 🧪 Disparos y recargas (animación; falta bala/sonido)
4. 🧪 Vida y daño (NPCs y jugadores, modo cooperativo)
5. 🧪 Misiones
6. 🧪 Contenedores, objetos recogidos y puertas
7. ⬜ Apariencia (requiere investigar cómo crear un NPC base por jugador)

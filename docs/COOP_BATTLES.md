# In-game team battles: integration plan

Status: **server and app are done; the in-game part is planned here but not built yet.**

| Piece | Status |
|---|---|
| Server lobbies, invites, ready, shared seed, turn relay, timeouts, results, team badges, helpers | ✅ done, tested (`server/internal/coop`) |
| Gyms and Elite Four solo/duo only, Champion up to 4 | ✅ enforced by the server |
| App: open lobby, invite, join, ready, start, report result | ✅ done, tested (`server/internal/launcher`) |
| Game: see others on your map as their own trainer (outfit + skin tone, idle/walk/run), with a marker as fallback | ✅ written (`src/coop/ghosts.cpp`), untested in game |
| Game: report caught legendaries to the room | ✅ written (`src/coop/legend.cpp`), untested in game |
| Game: legendary someone else owns → battle without Poké Balls; unclaimed ones released after a failed catch | ✅ written (`src/coop/bridge.cpp` + Mega's `SetupBattleWild`), untested in game |
| Game: **team challenges**: each teammate fights the leader in their own game; the game reports the result automatically; the team wins if everyone wins | ✅ written (`src/coop/battle.cpp` + Mega's `SetupBattleTrainer`), untested in game |
| Game: `[probe]` log line for every trainer battle (rule, trainer IDs, partner ID) | ✅ written; collects the data step 1 needs |
| Game: **tag battles (stage 1)**: your teammate's real team fights beside you in a 2-vs-2 multi battle, with the game's AI picking their moves | ✅ written (`src/coop/team.cpp`), untested in game |
| Game: fully live 2-vs-2 (each player picks their own moves, synced every turn) | ⏳ stage 2, after stage 1 works in game |

How a team challenge works today:
1. The team opens a lobby in the app and the host presses Start.
2. Each player's **next trainer battle** in their own game counts for the team.
3. When they're back in the overworld, `battle.cpp` reads the result from `BATTLE_SETUP_PARAM.result`, which it sets to a marker at setup so "unchanged" means "not finished", and sends `BATTLE_REPORT`.
4. When everyone has reported, the server ends the lobby. The team wins only if everyone won, and on a win the badge is recorded for the whole team.
5. Players without the co-op module can still have the host report the result by hand.

A player's **app and game are linked** by identity (same name and trainer ID in the same room). The lobby is made in the app, and the game hears `BATTLE_LOBBY` / `BATTLE_START` and reports for it.

**Unknowns the first test settles:** `BtlResult` is assumed to be 1 for a win. Every report logs the raw code as `[probe] battle result code N`, so check that it says 1 after a win.

## Why this lives in subsdk2, not subsdk3

The functions a battle sync must hook are **already hooked by the Mega module (subsdk2)**:

| Function | Offset | Used for |
|---|---|---|
| `SetupBattleTrainer` | `0x02c3b800` | Turn a gym or Elite Four fight into a 2-vs-2 multi battle, inject the partner's party, set the shared seed |
| `SetupBattleWild` | `0x02c3abc0` | Ask the server before a legendary encounter; cancel it if someone else owns that species |
| `createPokeAction_FromClientInstruction` | `0x021cdad0` | Capture the local player's chosen move each turn and send it as `BATTLE_ACTION` |
| `setupPokeAction_FromClientInstruction` | `0x021cdbf0` | Feed the partner's move (from `BATTLE_TURN`) into the partner slot instead of the AI |

Two exlaunch trampolines on the same address collide, as `src/mega/main.cpp` notes. So the battle code has to go **inside the existing subsdk2 callbacks**. subsdk3 can expose its network connection to subsdk2 through a small exported C function table, so subsdk2 doesn't need its own socket.

## Steps

1. **Start a team battle**
   - When you talk to a gym leader, an Elite Four member or Cynthia while in a lobby the server has started, read the lobby (kind, target, members, seed) from subsdk3.
   - In `SetupBattleTrainer`, switch the rule to a multi battle, put the partner's team (sent once at `BATTLE_START`, serialised `PokemonParam`s) in the ally slot, and seed the battle RNG with the lobby seed.
   - With every game using the same seed and the same inputs, every game computes the same battle. That's "lockstep".
2. **Exchange moves every turn**
   - `createPokeAction_FromClientInstruction`: when the local player confirms a move, send `BATTLE_ACTION {turn, data}`, where data is the serialised action (move slot / target / switch / item).
   - Wait until `BATTLE_TURN` arrives with everyone's actions, then let the turn run.
   - `setupPokeAction_FromClientInstruction`: for the partner's slot, use their action from `BATTLE_TURN` instead of the AI's choice.
   - An empty action means the partner timed out or disconnected: fall back to the AI for that slot, which the server already allows.
   - At the end, the host sends `BATTLE_RESULT`, and the server records badges for the team.
3. **Legendary guard (done)**
   - Mega's `SetupBattleWild` calls `coop_legend_check` (exported by subsdk3). For a tracked legendary, the co-op client sends `LEGEND_RESERVE` and waits up to 0.8 s. Ordinary Pokémon never wait.
   - If someone else owns it or is battling it, the battle runs with `isCantUseBall = true`: you can fight, but you can't catch it.
   - If it was reserved for you and isn't in your party ~10 s after you're back in the field, it's released (`LEGEND_RESULT escaped`). If it is in your party, the party scan confirms the catch.
   - If subsdk3 isn't installed, the lookup fails once and the Mega module behaves exactly as before.

## How to test (once there's a test loop)

1. Use one real game plus a bot from `coop-sim` that answers lobby messages, to check that the game sends `BATTLE_ACTION` every turn. Watch it with `coop-server -v`.
2. Two real games against the same gym leader: compare HP after every turn. Any difference means the games are out of sync.
3. Unplug one player mid-battle: the other should carry on with the AI controlling the partner.

## Tag battles (stage 1)

1. When your team challenge starts, your game sends your party to the server (`PARTY_SHARE`, 0x3E). The data is the game's own Pokémon bytes, copied as-is. The server passes it to your teammates' games (`PARTY_DATA`, 0x3F), including games that connect later.
2. When a teammate's team has arrived and you start a trainer battle, the Mega module's `SetupBattleTrainer` hook asks the co-op client first (`coop_tag_battle_override`):
   - The rule becomes Double.
   - A trainer who was alone is doubled, so it's 2 vs 2.
   - A partner is added: by default it uses the opponent's trainer data, so it looks like that trainer. Set `partner_trainer = N` in `pokemon-coop.ini` to use another trainer's look.
3. Right after setup, `team.cpp` replaces the partner's party (battle client 2) with your teammate's Pokémon. The Mega module skips handing Mega Stones to that client.
4. Story tag battles (which already have a partner) are left alone. Set `tag_battles = off` to turn this off.
5. With 3–4 players, the first teammate's team is used, since a multi battle has room for one partner.

**What the first test checks**, in the co-op log (the app's **In-game co-op** box → **Copy log**, or `[coop]` lines in Ryujinx's log):
- `Shared your team (N Pokémon …)` on both games.
- `Got player #X's team`.
- `Tag battle: you + teammate vs …`.
- `Tag battle: N of player #X's Pokémon are fighting beside you`.
- If it says "unexpected size" or "didn't make a partner slot", send the log.

## Everything in the game: chat and Solo / Duo

The co-op module draws its own overlay on top of the game (`src/coop/overlay.cpp`). It uses the same Dear ImGui + NVN renderer as Luminescent's debug menu (`src/common/imgui_backend`).

**Chat (in the game):**
- Press **T** or **Enter** to type, **Enter** to send, **Esc** to close.
- New messages show at the bottom left for 12 seconds.
- Typing needs Ryujinx's keyboard passthrough: *Options → Settings → Input → Enable direct keyboard access (HID) support*.
- While you type, the game doesn't see your controller, so keys mapped to buttons don't move you.

**Where is everyone:** press **Tab** (or open chat) to show a panel at the top right with each player's town or route. A green "(here)" means they're on your map; "in the co-op app" means their game isn't running yet. Names come from the same text the game shows when you enter an area (`src/coop/where.cpp`): `GameManager.mapInfo.ZoneData[zone].PokePlaceName` looked up in `dp_fld_areaname`.

**Friends off screen:** a friend on your map who's off screen gets an arrow at the edge of the screen pointing at them, with their name and distance in metres.

**Room news:** these go to everyone's chat as a gold line (`src/coop/news.cpp`):
- earning a badge
- entering the Hall of Fame for the first time
- catching a legendary or a shiny, or hatching a shiny

Things you already had when you joined aren't announced. A catch only counts when the game's "Pokémon caught" record goes up, so taking a Pokémon out of a box doesn't trigger it. Catches that go straight to a box (full party) aren't announced.

**Watching a battle live:** when someone in your room battles a Gym Leader, the Elite Four or the Champion (by the opposing trainer's `TrainerType`, the same check as the Solo/Duo prompt), chat says `* Aaroh is battling Roark: press B to watch`. Press **B** to open a live battle card at the top of your screen:
- both sides' Pokémon that are out, with level and HP bars (a `*` marks a shiny)
- balls for how many Pokémon each side has left
- a running log: `Infernape used Flamethrower!`, `Onix -62%`, `Onix fainted!`, `Roark sent out Cranidos!`
- the result at the end (won, lost, got away, caught it); the card closes 10 s later

Press **B** again to switch to another battle going on, or to stop watching. You keep playing while you watch.

**Watching in your own game (full battle):** pressing **B** first tries to play the friend's battle in your game: the real battle scene, their Pokémon and the opponent's, every move as it happened, live. If you join mid-battle, the turns so far play without move animations until you've caught up. Afterwards you're back where you were. It's in `src/coop/spectate.cpp`, using the battle-video replay the game already has:
- The battler's game sends the battle's random seed (`BATTLE_SETUP_PARAM.recRandSeed`), the trainer, rule, arena and weather, both parties (the same byte copy the duo uses), and the battle record as it grows (`BTL_CLIENT.m_recData`): watch frames 3, 5, 6 and 4.
- The server keeps those per battle, so a late watcher (`WATCH_JOIN` 0x44) gets them from the start.
- Your game sets up the same trainer battle (`EncountTools.SetupBattleTrainer`), puts in fresh copies of both parties (your own party is never touched), switches it to replay mode (`recordDataMode = PLAY`, `recBuffer`, `recRandSeed`, `bNoGainBattle`), and starts it (`FieldManager.EncountStart`).
- The replay clients (`BTL_CLIENT.SubProc_REC_SelectAction` / `SelectPokemon`) wait when they've caught up with the live battle.
- Afterwards `EncountTools.OnPostBattle` is skipped, so nothing from the watched battle is applied to your game.

Duo battles show the live card only, for now. If the replay can't start, you get the card.

How it works (`src/coop/watch.cpp`): the battler's game reads the battle once per phase, from the same `ServerCommandGenerator` hooks as the duo sync (after the duo's choices are in), and sends a small frame (`WATCH_FRAME` 0x43). The server passes it on to the rest of the room. Move names come from `BattleStr.GetWazaName`, Pokémon names from `PersonalSystem.GetMonsName`, the opponent's name from the battle's trainer data. The end of the battle is read from `MainModule.m_isFinalizeStarted`, and the result from `BATTLE_SETUP_PARAM.result`.

The host needs the latest app (its server passes the frames on); an older server just ignores them.

**Reconnecting:** if the connection drops, the game rejoins by itself, after 1 s and then every 5 s, also during menus and battles, and says "Reconnected" in chat. The server answers a ping every 2 s, so 8 s of silence also counts as a drop (Wi-Fi blip, Tailscale reconnect). After 30 s chat says it's still trying. A wrong password or a full room retries only every 30 s. A Duo battle in progress can't continue across a reconnect.

**Solo / Duo (in the game):** when a trainer battle is about to start and someone else is in your room, the battle script pauses and a box appears. This is the script engine's `RunEvCmd` hook on `_TRAINER_BTL_SET`, in `src/coop/duo.cpp`.
- **Solo**: the battle runs normally.
- **Duo**:
  - Opens a 2-player duo on the server for that trainer.
  - Posts `[DUO] … come talk to the same trainer to join me` in everyone's in-game chat.
  - Waits. **B** battles solo instead.
- A player who walks up to **the same trainer** while a duo is open gets **Join <name>** / **Solo**.
- Once both have joined and both teams have arrived, both games start the battle as a 2v2 tag battle with the other player's real team beside you (stage 1: the game's AI picks your partner's moves).
- Settings in `pokemon-coop.ini`:
  - `duo_ask = all` (default) asks before every trainer battle while someone else is in the room.
  - `duo_ask = off` never asks.
  - `duo_ask = 246,247,…` asks only for those trainer IDs. Every battle logs its trainer ID as `[probe] trainer battle: … enemies N`.

**Limits:**
- A trainer you've already beaten won't battle again, so you can only join a duo against a trainer you haven't beaten.
- Controller-only players can see chat and answer Solo / Duo, but need a keyboard to type.

## Live 2v2 (stage 2): both games play the same battle

In a duo, each of you picks moves for your own Pokémon, and both games play out those choices (`src/coop/sync.cpp`). The addresses come from the game's own code map (Il2CppDumper on Brilliant Diamond 1.3.0), and they match the offsets this repo already uses.

1. **Same randomness.** Every battle random generator that seeds itself calls `Dpr.Battle.Logic.Random.GenerateSeed()`. During a duo battle, that function hands out a fixed sequence derived from the server's seed (`BATTLE_START`), so both games roll the same numbers. Each seed is logged (`[sync] battle random seed #n`).
2. **Same choices, every phase.** The battle passes everyone's choices to `ServerCommandGenerator` once per phase:
   - `GenerateOperations`: the normal turn
   - `GenerateOperations_ForCover`: sending in a Pokémon after a faint
   - `GenerateOperations_ForInterruptPokeChange`: U-turn, Volt Switch, Baton Pass
   - `GenerateOperations_PokeChange_AfterFirstPokeIn`

   Before each phase, your game sends your choices, and the host also sends the opponent's. Then it waits for the server's `BATTLE_TURN` and swaps in your partner's choices. On the joining game, it also swaps in the host's opponent choices.
3. **Translated between the two games.** A choice is a packed 64-bit `BTL_ACTION_PARAM`:
   - `cmd`: bits 0–3
   - `pokeID`: bits 4–8
   - FIGHT `targetPos`: bits 9–12
   - ITEM `targetID`: bits 9–16

   Your Pokémon IDs and your partner's swap between the games, and so do battle positions 0 and 2. Both are remapped using the game's own `PokeID.PokeIdToClientId` / `GetClientBasePokeId`.

Every exchange also carries a fingerprint of all Pokémon's HP, plus the phase number. If the two games ever disagree, the `[sync]` log line says on which round, and chat warns you.

**Things to check in the first test** (`sync` lines in each PC's co-op log: the app's **Copy log**, or Ryujinx's log):
- The `battle random seed #1, #2…` values should be the same on both PCs.
- You shouldn't see any "drifted apart" or "phase … but the other game is in phase …" lines.
- Try a move aimed at your ally, a move that hits everything (Earthquake/Surf), a switch, an item, and a faint. Check that both screens agree.

## Defaults from the game's code map

- **Who asks Solo / Duo:** `duo_ask = bosses` (the default) asks only before Gym Leader, Elite Four and Champion battles. It reads the trainer's type from the game's trainer table (`TrainerSystem.GetTrainerData` → `TypeID`), using these `Dpr.Trainer.TrainerType` values:
  - Gym Leaders: `LEADER1..8` = 65, 78, 79, 80, 81, 82, 67, 83
  - Elite Four: `BIGFOUR1..4` = 68–71
  - Champion: `CHAMPION` = 72

  `duo_ask = all` asks before every trainer battle, `off` never asks, and a list of trainer IDs asks only for those.
- **What your partner looks like:** the player-character trainer, `HERO_01` = 487. Set `partner_trainer = 490` for `HEROINE_01`, or any trainer ID you like.

## Duo opponents: two of the leader's own teams

Gym Leaders, the Elite Four and the Champion fight alone, but a tag battle needs two trainers on each side. So in a duo the other side is the same leader with **two different teams**:
- the team you'd normally face;
- that leader's other team (same trainer type in the trainer table) whose lead Pokémon is closest in level, so both halves are about as strong.

`team.cpp` (`secondTeamOf`) reads the game's own trainer table (`TrainerSystem.get_TrainerTable` → `TrainerData` / `TrainerPoke`), so it follows Luminescent's data. The choice is logged as `Duo opponents: trainer A (lead LvX) and trainer B (lead LvY)`. If the table doesn't look as expected, it falls back to the same team twice.

## Where the co-op log is

The game has no permission to use the SD card, so the co-op client can't write files. Every co-op line goes to **Ryujinx's own log** instead, as `KernelSvc OutputDebugString: [coop] ...` (Ryujinx → **Open Logs Folder**, newest file). The app reads those lines and shows them under **PLAY**. Its **Copy log** button copies them to send when something goes wrong.

## Seeing your friends on the map

Friends on the same map show up as **their own trainer**: the outfit and skin tone they picked in their game, turning and playing idle, walk and run animations as they move. It works the way the game shows other players in the Underground (`UgOpcManager.CreateCharacter`):

1. Your game sends your outfit (`PlayerWork.playerFashion`), skin tone (`PlayerWork.colorID`) and gender when it joins; the server passes them on in `PLAYER_META`.
2. Their game looks up the outfit (`DataManager.GetCharacterDressData`) and loads `persons/field/<FieldGraphic>`: `AssetManager.AppendAssetBundleRequest`, then `DispatchRequests`, waiting until the request's status is Complete (13).
3. It instantiates the first GameObject in the bundle, sets `ColorVariation.ColorIndex` to the skin tone, and moves it with `BaseEntity.SetPositionDirect` / `SetYawAngleDirect`. Animations use the online-player indices (idle 0, walk 1, run 2), chosen from how fast the figure moves.

A yellow arrow bobs over your own head and each friend has their name over theirs (while you're in a room). The overlay draws them: the main thread projects a point just above each head with `Camera.main.WorldToScreenPoint` every frame, and the tags hide whenever the field stops updating (battles, menus, loading).

The model isn't registered with the game's entity list, so it doesn't block you or trigger events. If the outfit is unknown, the bundle fails, or loading takes over 10 s, a plain marker (a capsule) is shown instead. An outfit change shows up the next time that friend joins.

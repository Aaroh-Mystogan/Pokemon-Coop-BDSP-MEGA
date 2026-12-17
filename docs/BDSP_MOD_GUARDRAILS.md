# BDSP 1.3.0 / Luminescent Platinum 2.2F Modding Guardrails & Loopholes

> **Mandatory Pre-Flight Reference for All Development Chats**  
> Read this file before planning or implementing any C++ hook, linker/build change, custom map, `ev_script`, `masterdatas`, or `Message/english` patch in `Pokemon-Coop-BDSP-MEGA`. Every item below is a real crash, softlock, or regression we hit and verified in-game on Switch / Ryujinx.

---

## 1. Architecture, Linker & `subsdk2` Hook Safety

- **Layered Mod Layout (`z_MegaExtension`)**:
  - This repo builds `exefs/subsdk2` (`MegaExtension_Diamond_nso`) and delta RomFS files layered **after** `Luminescent Platinum 2.2F` (`subsdk1`) on Pokémon Brilliant Diamond v1.3.0 (`0100000011D90000`).
  - Keep the Ryujinx mod folder named `z_MegaExtension` so it loads alphabetically after `Luminescent Platinum 2.2F`, and set Ryujinx Memory Manager Mode to **Software** (prevents `subsdk1` boot crashes).
  - Never overwrite or break `subsdk1` hooks. Always check `src/mod/` (Lumi's hook table) before choosing a hook target in `src/mega/`.
- **CRITICAL — Never Use `HOOK_DEFINE_INLINE` in `subsdk2`**:
  - `exlaunch`'s `inline_impl.cpp` trampoline+4 skip and unsaved NEON registers crash on Switch ASLR when `subsdk2` is `>= 128 MB` away from the target. Always use `HOOK_DEFINE_TRAMPOLINE`.
- **CRITICAL — `subsdk1` vs `subsdk2` Hook-Chaining Crash (`isUnsafeToChainTrampoline`)**:
  - Never blindly call `Hook::InstallAtOffset(offset)` in `src/mega/main.cpp` on an offset that `subsdk1` may already hook.
  - Two distinct crash modes:
    1. **Existing 16/20-byte absolute jump stub (`LDR X17, #8; BR X17; .quad ptr`)** from `subsdk1` (`HOOK_DEFINE_REPLACE`): installing a trampoline causes `__fix_instructions` to decode the raw 8-byte pointer as ARM64 instructions and crash.
    2. **Existing 4-byte short branch (`B imm26`)** when `subsdk2`'s callback is `>= 128 MB` away: `HookFuncImpl` emits a 16/20-byte stub overwriting `offset + 4`, which `subsdk1`'s trampoline jumps back to on `Orig()`, executing raw pointer bytes as instructions.
  - **Rule**: Always install `subsdk2` trampolines through `mega::installTrampolineIfSafe<Hook>(offset)` (defined in `src/mega/main.cpp`), or hook a clean, unhooked caller/callee offset.
- **Two-Phase Hook Installation (`exl_main` vs `installSharedPostInitHooks`)**:
  - `exl_main` (single-threaded before `nnMain`) may **only** install strictly non-colliding hooks with zero `subsdk1` overlap (`ItemData$$GetParam`, `UIManager$$GetPokemonIconData`, `AssetManager$$AppendAssetBundleRequest`, `AssetManager$$UnloadAssetBundle`, `MessageManager$$GetSimpleMessage`, `UIText$$SetupMessage_Label/Index`, `BUIWazaList$$OnSubmit`, `CalcActionPriority$$Execute`, `ProcessActionCore$$action`, `setupPokeAction_FromClientInstruction`, `createPokeAction_FromClientInstruction`).
  - Any hook that may overlap `subsdk1` must be installed lazily inside `mega::installSharedPostInitHooks()` (triggered on first `ItemData$$GetParam` call, after `subsdk1` finishes patching) via `mega::installTrampolineIfSafe<Hook>(offset)`.
  - Dynamic vtable / IL2CPP reflection hooks (e.g., `BattleViewSystem::CMD_ChangeWheather` vtable slot 245, `BattleWeatherSystem::CheckAlreadyChanged`/`LoadWeatherEffect`) must be installed lazily once `safeGetBattleViewCore()` is non-null.
- **Linker, CMake & NSO Verification Rules**:
  - `CMakeLists.txt` (`add_module(2 MegaExtension ...)` in `cmake/modules.cmake`) links `exefs/subsdk2` with `module/module.ld`, `module/module.specs.template`, `-nostartfiles`, C++23/C17, `-fpermissive -fPIC`, and `-DCMAKE_TOOLCHAIN_FILE=cmake/toolchain.cmake` inside `devkitpro/devkita64:latest` targeting `MegaExtension_Diamond_nso`.
  - Always validate the built binary with `python3 scripts/verify_nso.py build/MegaExtension_Diamond_out/subsdk2` (verifies `NSO0` header, LZ4 segment decompression, and a reachable `MOD0` header from the entry point).
- **Zero Dynamic Allocations & Zero Leaks in C++ Hooks**:
  - Never call `malloc`, `new`, `il2cpp_object_new`, or `System::String::Create` inside hot or gameplay hooks unless strictly required and owned by IL2CPP GC; prefer stack/static/constexpr storage and `noexcept` guards.
  - Never allocate `System::String::Create` at 60 FPS inside `OnUpdate` hooks—cache UI state so text only updates on state change (see `updateMegaBattleBanner`).
- **Early Boot / Unloaded Save Safety**:
  - Never call `PlayerWork::get_instance()` unconditionally during early boot or before checking:
    1. `PlayerWork::getClass() != nullptr` -> `pwClass->initIfNeeded()`
    2. `*PlayerWork::Method$PlayerWork_get_instance != nullptr`
    3. `pw != nullptr && pw->fields._loadResult == PlayerWork::LoadResult::SUCCESS`
    4. `pw->fields._saveData.fields.boolValues != nullptr` and `max_length > targetFlag`
  - **Compile Trap**: `FlagWork` does **not** expose `FlagWork::getClass()` in this codebase's headers; validate readiness through `PlayerWork` (see `newworld::isFlagWorkReady()` in `src/mega/new_world_flags.hpp`).
  - Always null-guard `BattleViewCore` (via `safeGetBattleViewCore()`) and party/Pokédex arrays (`max_length` bounds check + `IsNull()` + `IsEgg()`).
  - Use an RAII atomic reentrancy guard (`newworld::ScopedAtomicLock`) around any hook that reads/writes save flags or calls back into game APIs.
- **Registering New Zones / Areas in C++**:
  - Any custom zone/area added to BDSP must be kept in sync across `src/mod/data/zones.h` (`ZONES[]` and `ZONE_CODES[]`, protected by `static_assert`), `src/mod/data/areas.h`, and `src/mod/features/area_zone_codes.cpp` (`Convert_AreaID`, `Convert_ZoneID`, `ConvertZoneIDToArriveFlag`, `StackMapChange` at `0x02c59104`).
  - Verify `AreaID`/`ZoneID` enum indices match `MapInfo` / `masterdatas` (`PlaceData_*`, `MapWarp_*`, `StopData_*`).

---

## 2. IL2CPP ABI, AssetBundles & Battle/Form Traps

- **IL2CPP ABI & Reflection**:
  - Always pass explicit `nullptr` for `MethodInfo*` (`x1`) when calling IL2CPP methods via raw function pointer (e.g., `BTL_ACTION_PARAM::get_gen_cmd` at `0x01f4d680`).
  - Call `system_load_typeinfo(...)` and `getClass()->initIfNeeded()` before accessing static fields or constructing IL2CPP objects.
  - When scanning `Il2CppFieldInfo` on an object instance, skip static/literal fields (`(fi.type->bits & (0x0010U | 0x0040U)) != 0`) because their offsets index `static_fields`, not the instance.
- **AssetBundle Refcount Symmetry & `Dpr.bin` Registration**:
  - Any bundle path rewrite in `AssetManager$$AppendAssetBundleRequest` (e.g., `pokemons/field/` -> `pokemons/battle/`) **must** be mirrored identically in `AssetManager$$UnloadAssetBundle` so AssetBundle refcounts stay balanced (zero leaks).
  - Never swap `SheetCatalog::AssetBundleName` in `DataManager$$GetPokemonCatalog` unless the custom Switch bundle is packed **and** registered in `Dpr.bin` (`md->hasCustomModel` guard).
- **Items, Forms, Weather & Audio Traps**:
  - Keep all custom item IDs strictly `< 1278` (`SAV8BS.MaxItemID` / `ItemTable` bounds).
  - Never call `ChangeFormNo()` on a fainted Pokémon (`IsHpZero()` can recalculate/restore HP); write `m_accessor->SetFormNo(0)` instead. Never mutate `m_formNo` mid-battle on fainting—revert after `isBattleEnded()`.
  - Normalize out-of-range Mega `formNo` -> `0` before passing to `LoadPersonalData`, `LoadGrowTable`, `GetGrowTable`, `LoadEvolutionTable`, and `SubContents_Utils$$PlayVoice`.
  - Primal/custom battle weather IDs (`5, 6, 7`) exceed `BTLV_WEATHER_MAX` (`6`) in `EnvironmentController`/`LoadWeatherParam`; route through vanilla view weather slots (`2, 1, 4`) and swap the effect prefab in `BattleWeatherSystem$$LoadWeatherEffect`.
  - Legends: Z-A Megas (17 forms) lack `Play_PV_{sp}_{fm}_{00,01,02}` Wwise events in `Delphis_Main.bnk`; remap missing FNV-1 hashes to base form cries.
  - On mid-battle form change, fire `CHANGE_TOKUSEI_AFTER` + `MEMBER_IN_EVO` + `MEMBER_IN_COMP` instead of `MEMBER_IN` so entry hazards (Stealth Rock, Spikes, Sticky Web) do not re-trigger.

---

## 3. BDSP 1.3.0 `ev_script` Loopholes & Verified Signatures

- **`_MAP_CHANGE` (`op=285`) and `_MAP_CHANGE_NONE_FADE` (`op=286`)**:
  - **CRITICAL**: In BDSP 1.3.0, working warps use **2 arguments ONLY**: `(argType=5: string zoneCode, argType=1: float locatorIndex)` — e.g., `op=286 (str:"D18", f:0)`, `op=286 (str:"T02", f:2)`, `op=286 (str:"D30", f:2)`.
  - **DO NOT** use the legacy 5-float DS-era signature `(zoneIdFloat, 0, x, y, dir)` — `EvCmdMapChangeNoneFade` reads `arg0` as a string, so passing a float causes it to silently no-op and leave the player on the current map.
  - To place the player at custom coordinates after `op=286`, call `op=1062` (`_OBJ_POS_CHANGE_WORLD`) + `op=506` (`_SXY_DIR_CHANGE`) **immediately after `op=286` while the screen is still faded out**, before `_WHITE_IN` (`op=282`) / `_BLACK_IN` (`op=284`):
    - World coordinates in BDSP: `worldX = -gridX`, `worldY = groundHeight` (e.g., `5f` for Flower Paradise `D18`, verified from vanilla `d18/ev_d18_legend_01`), `worldZ = +gridY`.
- **Fade & Wait Opcodes**:
  - `_WHITE_OUT`: `op=281 (str:"SCR_WIPE_DIV", f:6)` followed by `op=784 ()` (`_FADE_WAIT`).
  - `_WHITE_IN`: `op=282 (str:"SCR_WIPE_DIV", f:6)` followed by `op=784 ()` (`_FADE_WAIT`).
  - `_BLACK_OUT` / `_BLACK_IN`: `op=283` / `op=284` with `(str:"SCR_WIPE_DIV", f:3 or 6)` + `op=784 ()`.
- **Script Entry / Exit & Battle Blackout Safety**:
  - Talk NPCs start with `op=151` (`_TALK_OBJ_START`) and end with `op=153` (`_TALK_OBJ_END`) + `op=3` (`_END`).
  - Position/cutscene triggers start with `op=155` (`_EVENT_START`) and end with `op=157` (`_EVENT_END`) + `op=3` (`_END`).
  - After `_WILD_BTL_SET` (`op=401`), always check `_SEACRET_POKE_RETRY_CHECK` (`op=346`): if `== 0` (player blacked out and was warped to a Pokémon Center), jump straight to a bare `_END` (`op=3`) label—**never** run `_TALK_OBJ_END` (`op=153`) on an unloaded map.
  - Always zero temp work registers (`ScwkTemp1 = 239`, etc.) before conditional scan loops so stale values never misfire branches.

---

## 4. `Message/english` Dialogue Formatting (Chat Box Freeze & Tiny-Font Bug)

- **Never clone `arr.Children.Last()`** when injecting new labels into `english_dp_scenario3` (or other MSBT assets): the last entry can have non-standard `styleInfo` (tiny font / wrong `controlID`), which shrinks text and freezes/crashes the dialogue box.
- **Always clone `arr.Children[0]`** and explicitly set:
  - `styleInfo.styleIndex = 0`, `colorIndex = -1`, `fontSize = 54`, `maxWidth = 1080`, `controlID = 0`
  - Clear `tagDataArray.Array`
  - Wrap text at **<= 44 chars per line** into `wordDataArray.Array` with:
    - Non-last lines: `patternID = 7`, `eventID = (i % 2 == 0) ? 1 : 3` (`1` = newline, `3` = page scroll)
    - Last line: `patternID = 0`, `eventID = 7` (message end)
    - `tagIndex = -1`, `tagValue = 0f`, `strWidth = line.Length * 13.5f`
- **Clobber Warning**: Running `PatchMegaWorld` without `--messages-only` overwrites `Dpr/ev_script` from the Luminescent base! Always pass `--messages-only` when only updating Mega Stone dialogues, or re-run `PatchNewWorld` after any `ev_script` rebuild.

---

## 5. `Dpr/masterdatas` & RomFS Mirroring

- **Overworld `PlaceData` Dual-Placement**:
  - Zones inside shared overworld areas (like `D18` Flower Paradise inside `A08`) require NPCs to be placed in **both** `PlaceData_D18` (height layer `0`) and `PlaceData_A08` (height layer `10`) so they load whether entered by walking or warping.
- **Always Mirror `romfs-delta/` -> `romfs/`**:
  - Any asset bundle modified in `romfs-delta/Data/StreamingAssets/AssetAssistant/` (`Dpr/masterdatas`, `Dpr/ev_script`, `Message/english`, etc.) must be copied byte-identically to `romfs/Data/StreamingAssets/AssetAssistant/` so local Ryujinx testing and CI artifacts stay in sync.
- **LZ4 Repacking**:
  - Always repack modified Unity asset bundles with `AssetBundleCompressionType.LZ4` (AssetsTools.NET) and run a round-trip readback verification on every patched script/dialogue/NPC before committing.

---

## 6. Reserved Save Flags & Works (Collision-Free Allocations)

Do **not** reuse any of these IDs for new features:
- **`FlagWork_Flag` `3500–3520`** (New World):
  - `3500–3505`: `FLAG_CAUGHT_ARTICUNO` .. `FLAG_CAUGHT_SUICUNE`
  - `3506–3511`: `FLAG_BRIEFED_ARTICUNO` .. `FLAG_BRIEFED_SUICUNE`
  - `3512`: `FlagRowanCalled` (Twinleaf post-League doorstep summon seen)
  - `3513–3518`: `FLAG_LEARNED_TRAVEL_ARTICUNO` .. `FLAG_LEARNED_TRAVEL_SUICUNE`
  - `3519`: `FlagRowanNpcHide` (hide flag for `T01_NW_DOCTOR`)
  - `3520`: `FlagRowanNoneHint` (one-time Sandgem Lab hint when 0/6 Legendaries caught; kept separate from `3512` so Twinleaf never silences Rowan's Lab hint)
- **`FlagWork_Work` `490`**: `WorkT01Trigger` (Twinleaf doorstep `StopData_A01` trigger; `< 500`, verified unused across all `ev_script` and `StopData`).
- **Standard Temp Works**: `ScwkTemp0 = 238`, `ScwkTemp1 = 239`, `ScwkAnswer = 246`.

---

## 7. Git, CI & Branch Hygiene

- **Branch Separation**:
  - `main`: stable merged baseline (PR #2 merged `edfaebe`). Never commit experimental New World work directly to `main`.
  - `feature/mega-evolution`: Mega Evolution features & fixes only (zero New World commits).
  - `feature/new-world`: New World map, scripts, and hooks.
- **CI Trigger (`.github/workflows/build.yml`)**:
  - Any new feature branch that needs automatic `subsdk2` GitHub Actions builds must be listed under `on.push.branches` in `.github/workflows/build.yml`.
- **Tooling & Environment**:
  - `.NET 11` SDK is at `/opt/homebrew/bin/dotnet` (`<TargetFramework>net11.0</TargetFramework>`); reference `AssetsTools.NET.dll` locally from `scripts/tools/MegaBundleTool/bin/Release/net11.0/AssetsTools.NET.dll` so tools build offline without NuGet network calls.
  - Never save tokens/secrets to disk or `.git/config`, and never create backup files in the repo.

# SMMWE Online

A mod for Super Mario Maker World Engine (PC, 64-bit) that adds **local online (LAN)** functionality, designed for use with Radmin VPN.

> Status: In development (phase 2, testing). Includes a lobby menu, chat, shared levels, and "ghost" players over LAN. May be unstable.

## Planned Features
- A local online menu, accessible via the yellow "World Levels" (Niveles Mundiales) multiplayer button, featuring IP address and username input.
- A lobby system where the host selects a level, and all other players join automatically.
- In-game chat (accessible via the 'T' key).
- Ability to see other players within a level.
- Compatibility with "Mario Challenge" (Desafío Mario).

## How It Works
"SMMWE Online.exe" creates a copy of the game (SMM_WE_online.exe), injects Aurie, and launches it. The mod's DLL files are then loaded into this instance. The original SMM_WE.exe file remains unmodified.

## Installation and Testing
1. Extract the files into a clean installation of the game, alongside SMM_WE.exe.
2. Run "SMMWE Online.exe".
3. You should see "SMMWE Online loaded" in the top-left corner. Press F9 while in the "World Levels" menu, during gameplay, or while in "Mario Challenge."

Uses Aurie and YYToolkit (AurieFramework). This is an unofficial mod; it is not affiliated with the game's creators or Nintendo.

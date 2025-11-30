# Multiplayer Coin Collector (UDP)

## Description
This is a real-time multiplayer coin collector game built using raw UDP sockets in C++.  
A central authoritative server manages players, coins, and scoring.  
Clients only send movement input and receive game state from the server.

## Features
- Two-player multiplayer
- Random coin spawning
- Server-side collision detection
- Server-authoritative scoring
- Simulated ~200ms network latency
- Smooth rendering using interpolation

## Build Instructions

### Compile Server in server folder
g++ main.cpp -o server -std=c++17 -pthread

### Compile Client in client folder
g++ main.cpp -o client -std=c++17 -pthread

## Run Instructions

### Start Server
./server

shell
Copy code

### Start Two Clients (in separate terminals)
./client

pgsql
Copy code

## Controls

| Key | Action |
|-----|--------|
| W   | Move up |
| A   | Move left |
| S   | Move down |
| D   | Move right |
| X / Space | Stop |
| Q   | Quit |

## Network Simulation
The server simulates approximately 200ms latency on all message handling using
queued delayed processing.

## Interpolation
The client interpolates player positions between server updates to prevent stutter.

## Demo Video
(Add your unlisted video link here)

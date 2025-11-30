// server_udp.cpp
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <random>
#include <string>
#include <vector>
#include <sstream>
#include <thread>

using namespace std;
using namespace std::chrono;

constexpr int PORT = 55001;
constexpr int MAX_PLAYERS = 2;
constexpr int TICK_RATE = 30;
constexpr int SPAWN_INTERVAL_MS = 3000;
constexpr float MOVE_SPEED = 0.3f;      
constexpr float COIN_RADIUS = 0.5f;
constexpr auto SIM_LATENCY = 200ms;

constexpr float WORLD_MIN = -5.0f;
constexpr float WORLD_MAX =  5.0f;

struct PlayerState {
    int id = 0;
    float x = 0.0f;
    float y = 0.0f;
    int score = 0;

    bool connected = false;
    sockaddr_in addr{};
    socklen_t addrLen = 0;
};

struct Coin {
    float x = 0.0f;
    float y = 0.0f;
    bool active = false;
};

struct PendingIncoming {
    steady_clock::time_point deliverTime;
    string msg;
    sockaddr_in addr;
    socklen_t addrLen;
};

struct PendingOutgoing {
    steady_clock::time_point sendTime;
    string msg;
    sockaddr_in addr;
    socklen_t addrLen;
};

bool running = true;

mt19937 rng(random_device{}());
uniform_real_distribution<float> distPos(WORLD_MIN, WORLD_MAX);

vector<PlayerState> players;
vector<Coin> coins;
vector<PendingIncoming> incomingQueue;
vector<PendingOutgoing> outgoingQueue;

// Utility: set non-blocking mode on socket
bool setNonBlocking(int sock) {
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags == -1) return false;
    if (fcntl(sock, F_SETFL, flags | O_NONBLOCK) == -1) return false;
    return true;
}

// Spawn a coin at random position
void spawnCoin() {
    Coin c;
    c.x = distPos(rng);
    c.y = distPos(rng);
    c.active = true;
    coins.push_back(c);
}

// Find player by address
int findPlayerIndexByAddr(const sockaddr_in &addr) {
    for (size_t i = 0; i < players.size(); ++i) {
        if (!players[i].connected) continue;
        if (players[i].addr.sin_addr.s_addr == addr.sin_addr.s_addr &&
            players[i].addr.sin_port == addr.sin_port) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void queueSendTo(const string &msg, const sockaddr_in &addr, socklen_t addrLen) {
    PendingOutgoing po;
    po.sendTime = steady_clock::now() + SIM_LATENCY;
    po.msg = msg;
    po.addr = addr;
    po.addrLen = addrLen;
    outgoingQueue.push_back(po);
}

void handleMessage(const PendingIncoming &pin) {
    const string &msg = pin.msg;
    const sockaddr_in &addr = pin.addr;
    socklen_t addrLen = pin.addrLen;

    if (msg.rfind("JOIN", 0) == 0) {
        // Check if this address is already registered
        int idx = findPlayerIndexByAddr(addr);
        if (idx != -1) {
            // Already have this player, just re-send ID
            string reply = "ID " + to_string(players[idx].id) + "\n";
            queueSendTo(reply, addr, addrLen);
            return;
        }

        // New player
        if ((int)players.size() >= MAX_PLAYERS) {
            cout << "[SERVER] Max players reached, ignoring JOIN.\n";
            return;
        }

        PlayerState p;
        p.id = (int)players.size() + 1;
        p.connected = true;
        p.addr = addr;
        p.addrLen = addrLen;
        players.push_back(p);

        cout << "[SERVER] Player " << p.id << " joined from "
             << inet_ntoa(addr.sin_addr) << ":" << ntohs(addr.sin_port) << "\n";

        string reply = "ID " + to_string(p.id) + "\n";
        queueSendTo(reply, addr, addrLen);
    }
    else if (msg.rfind("INPUT", 0) == 0) {
        int dx, dy;
        if (sscanf(msg.c_str(), "INPUT %d %d", &dx, &dy) == 2) {
            int idx = findPlayerIndexByAddr(addr);
            if (idx >= 0) {
                PlayerState &p = players[idx];

                // ONE-STEP MOVEMENT HERE:
                p.x += dx * MOVE_SPEED;
                p.y += dy * MOVE_SPEED;

                // keep inside world bounds
                if (p.x < WORLD_MIN) p.x = WORLD_MIN;
                if (p.x > WORLD_MAX) p.x = WORLD_MAX;
                if (p.y < WORLD_MIN) p.y = WORLD_MIN;
                if (p.y > WORLD_MAX) p.y = WORLD_MAX;

            }
        }
    }
}

void broadcastState() {

    int activeCoins = 0;
    for (auto &c : coins) {
        if (c.active) ++activeCoins;
    }

    ostringstream oss;
    oss << "STATE " << players.size() << " " << activeCoins;
    for (auto &p : players) {
        oss << " " << p.id << " " << p.x << " " << p.y << " " << p.score;
    }
    for (auto &c : coins) {
        if (!c.active) continue;
        oss << " " << c.x << " " << c.y;
    }
    oss << "\n";
    string msg = oss.str();

    for (auto &p : players) {
        if (!p.connected) continue;
        queueSendTo(msg, p.addr, p.addrLen);
    }
}

void gameTick() {
    // Coin collision
    for (auto &p : players) {
        if (!p.connected) continue;
        for (auto &c : coins) {
            if (!c.active) continue;
            float dx = p.x - c.x;
            float dy = p.y - c.y;
            float dist2 = dx * dx + dy * dy;
            if (dist2 <= COIN_RADIUS * COIN_RADIUS) {
                c.active = false;
                p.x = c.x;
                p.y = c.y;
                ++p.score;
                cout << "[SERVER] Player " << p.id
                     << " picked a coin! Score=" << p.score << "\n";
            }
        }
    }
}

void serverLoop(int sockfd) {
    using clock = steady_clock;
    auto tickDuration = milliseconds(1000 / TICK_RATE);
    auto nextTick = clock::now();
    auto lastSpawn = clock::now();

    while (running) {
        auto now = clock::now();

        for (;;) {
            char buf[1024];
            sockaddr_in src{};
            socklen_t srclen = sizeof(src);
            ssize_t n = recvfrom(sockfd, buf, sizeof(buf) - 1, 0,
                                 (sockaddr*)&src, &srclen);
            if (n <= 0) break; // no more data

            buf[n] = '\0';
            PendingIncoming pin;
            pin.deliverTime = now + SIM_LATENCY;
            pin.msg = string(buf);
            pin.addr = src;
            pin.addrLen = srclen;
            incomingQueue.push_back(pin);
        }

        now = clock::now();
        for (auto it = incomingQueue.begin(); it != incomingQueue.end();) {
            if (it->deliverTime <= now) {
                handleMessage(*it);
                it = incomingQueue.erase(it);
            } else {
                ++it;
            }
        }

        if (now >= nextTick) {
            while (now >= nextTick) {
                gameTick();

                auto sinceSpawn = duration_cast<milliseconds>(now - lastSpawn).count();
                if (sinceSpawn >= SPAWN_INTERVAL_MS) {
                    spawnCoin();
                    lastSpawn = now;
                }

                broadcastState();
                nextTick += tickDuration;
            }
        }

        now = clock::now();
        for (auto it = outgoingQueue.begin(); it != outgoingQueue.end();) {
            if (it->sendTime <= now) {
                sendto(sockfd, it->msg.c_str(), it->msg.size(), 0,
                       (sockaddr*)&it->addr, it->addrLen);
                it = outgoingQueue.erase(it);
            } else {
                ++it;
            }
        }

        this_thread::sleep_for(1ms);
    }
}

int main() {
    signal(SIGINT, [](int) {
        running = false;
        cout << "\n[SERVER] Shutting down...\n";
    });

    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket");
        return 1;
    }

    int opt = 1;
    if (setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(PORT);

    if (::bind(sockfd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(sockfd);
        return 1;
    }

    if (!setNonBlocking(sockfd)) {
        cerr << "[SERVER] Failed to set non-blocking mode.\n";
    }

    cout << "[SERVER] UDP server listening on port " << PORT << "...\n";
    players.reserve(MAX_PLAYERS);

    serverLoop(sockfd);

    close(sockfd);
    return 0;
}

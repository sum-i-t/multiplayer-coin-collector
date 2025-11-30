// client_udp.cpp
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <sstream>

using namespace std;
using namespace std::chrono;

constexpr const char* SERVER_IP = "127.0.0.1";
constexpr int PORT = 55001;
constexpr int RENDER_FPS = 30;

constexpr float WORLD_MIN = -5.0f;
constexpr float WORLD_MAX =  5.0f;
constexpr int GRID_W = 21;
constexpr int GRID_H = 21;

struct TermiosGuard {
    termios oldt{};
    bool ok = false;
    TermiosGuard() {
        if (tcgetattr(STDIN_FILENO, &oldt) == 0) {
            termios newt = oldt;
            newt.c_lflag &= ~(ICANON | ECHO);
            tcsetattr(STDIN_FILENO, TCSANOW, &newt);
            ok = true;
        }
    }
    ~TermiosGuard() {
        if (ok) tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
    }
};

struct PlayerRenderState {
    int id = 0;
    float x = 0.0f;
    float y = 0.0f;
    int score = 0;
    steady_clock::time_point timestamp;
};

struct CoinRenderState {
    float x = 0.0f;
    float y = 0.0f;
};

// Shared state
vector<PlayerRenderState> lastState;
vector<PlayerRenderState> currentState;
vector<CoinRenderState> coinsState;
mutex stateMutex;

bool runningClient = true;
int myId = -1;
int sockfd = -1;

// Convert world coords to grid indices
bool worldToGrid(float x, float y, int &gx, int &gy) {
    float nx = (x - WORLD_MIN) / (WORLD_MAX - WORLD_MIN);
    float ny = (y - WORLD_MIN) / (WORLD_MAX - WORLD_MIN);

    if (nx < 0.0f || nx > 1.0f || ny < 0.0f || ny > 1.0f) return false;

    gx = static_cast<int>(nx * (GRID_W - 1) + 0.5f);
    gy = static_cast<int>((1.0f - ny) * (GRID_H - 1) + 0.5f); // flip Y
    return true;
}

// Parse STATE message from server
void parseStateMessage(const string &msg) {
    istringstream iss(msg);
    string header;
    if (!(iss >> header)) return;
    if (header != "STATE") return;

    int numPlayers = 0, numCoins = 0;
    if (!(iss >> numPlayers >> numCoins)) return;

    vector<PlayerRenderState> newPlayers;
    newPlayers.reserve(numPlayers);
    for (int i = 0; i < numPlayers; ++i) {
        PlayerRenderState p;
        if (!(iss >> p.id >> p.x >> p.y >> p.score)) return;
        newPlayers.push_back(p);
    }

    vector<CoinRenderState> newCoins;
    newCoins.reserve(numCoins);
    for (int i = 0; i < numCoins; ++i) {
        CoinRenderState c;
        if (!(iss >> c.x >> c.y)) return;
        newCoins.push_back(c);
    }

    {
        lock_guard<mutex> lock(stateMutex);
        lastState = currentState;
        currentState = newPlayers;

        auto now = steady_clock::now();
        for (auto &p : currentState) {
            p.timestamp = now;
        }
        if (lastState.empty()) lastState = currentState;
        coinsState = newCoins;
    }
}

void networkReceiveLoop() {
    char buffer[1024];

    while (runningClient) {
        ssize_t n = recv(sockfd, buffer, sizeof(buffer) - 1, 0);
        if (n <= 0) {
            this_thread::sleep_for(5ms);
            continue;
        }

        buffer[n] = '\0';
        string line(buffer);

        if (line.rfind("ID", 0) == 0) {
            int id;
            if (sscanf(line.c_str(), "ID %d", &id) == 1) {
                myId = id;
                cout << "\nAssigned Player ID: " << myId << "\n";
            }
        } else if (line.rfind("STATE", 0) == 0) {
            parseStateMessage(line);
        }
    }
}

void sendInputIntent(int dx, int dy) {
    if (sockfd < 0) return;
    string msg = "INPUT " + to_string(dx) + " " + to_string(dy) + "\n";
    send(sockfd, msg.c_str(), msg.size(), 0);
}

void inputLoop() {
    TermiosGuard tg;
    cout << "Controls: WASD to move, x/space to stop, q to quit\n";

    while (runningClient) {
        char ch;
        ssize_t n = read(STDIN_FILENO, &ch, 1);
        if (n <= 0) continue;

        int dx = 0, dy = 0;
        if (ch == 'q') {
            runningClient = false;
            break;
        } else if (ch == 'w') {
            dy = 1;
        } else if (ch == 's') {
            dy = -1;
        } else if (ch == 'a') {
            dx = -1;
        } else if (ch == 'd') {
            dx = 1;
        }

        if (dx != 0 || dy != 0 || ch == 'x' || ch == ' ') {
            sendInputIntent(dx, dy);
        }
    }
}

void renderLoop() {
    using clock = steady_clock;
    auto frameDuration = milliseconds(1000 / RENDER_FPS);
    auto nextFrame = clock::now();

    while (runningClient) {
        nextFrame += frameDuration;

        vector<PlayerRenderState> last, curr;
        vector<CoinRenderState> coinsCopy;
        {
            lock_guard<mutex> lock(stateMutex);
            last = lastState;
            curr = currentState;
            coinsCopy = coinsState;
        }

        auto renderTime = clock::now();
        vector<string> grid(GRID_H, string(GRID_W, '.'));

        // Place coins
        for (const auto &c : coinsCopy) {
            int gx, gy;
            if (worldToGrid(c.x, c.y, gx, gy)) {
                grid[gy][gx] = 'o'; // coin
            }
        }

        // Players with interpolation
        for (size_t i = 0; i < curr.size(); ++i) {
            float x = curr[i].x;
            float y = curr[i].y;

            if (i < last.size()) {
                auto stateDiffMs = duration_cast<milliseconds>(
                    curr[i].timestamp - last[i].timestamp
                ).count();
                auto renderDiffMs = duration_cast<milliseconds>(
                    renderTime - curr[i].timestamp
                ).count();

                if (stateDiffMs > 0) {
                    float alpha = (float)renderDiffMs / (float)stateDiffMs;
                    if (alpha < 0.0f) alpha = 0.0f;
                    if (alpha > 1.0f) alpha = 1.0f;

                    x = last[i].x + alpha * (curr[i].x - last[i].x);
                    y = last[i].y + alpha * (curr[i].y - last[i].y);
                }
            }


            int gx, gy;
            if (!worldToGrid(x, y, gx, gy)) continue;

            char symbol;
            if (curr[i].id == 1) symbol = '*';
            else if (curr[i].id == 2) symbol = '#';
            else symbol = 'P';

            grid[gy][gx] = symbol;
        }

        // Clear screen
        cout << "\x1B[2J\x1B[H";
        cout << "Player ID: " << myId << "\n";
        cout << "Controls: WASD to move, x/space to stop, q to quit\n\n";

        for (int y = 0; y < GRID_H; ++y) {
            for (int x = 0; x < GRID_W; ++x) {
                cout << grid[y][x];
            }
            cout << "\n";
        }

        cout << "\nScores:\n";
        for (const auto &p : curr) {
            cout << "  Player " << p.id << " : " << p.score;
            if (p.id == myId) cout << "  <-- YOU";
            cout << "\n";
        }

        this_thread::sleep_until(nextFrame);
    }
}

int main() {
    sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket");
        return 1;
    }

    sockaddr_in serverAddr{};
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(PORT);
    if (inet_pton(AF_INET, SERVER_IP, &serverAddr.sin_addr) <= 0) {
        perror("inet_pton");
        close(sockfd);
        return 1;
    }

    // "Connect" UDP socket to server to simplify send/recv
    if (connect(sockfd, (sockaddr*)&serverAddr, sizeof(serverAddr)) < 0) {
        perror("connect");
        close(sockfd);
        return 1;
    }

    cout << "Connected to server " << SERVER_IP << ":" << PORT << " via UDP.\n";

    // Send JOIN
    const char *joinMsg = "JOIN\n";
    send(sockfd, joinMsg, strlen(joinMsg), 0);
    cout << "Sent JOIN request. Waiting for ID...\n";

    thread netThread(networkReceiveLoop);
    thread inThread(inputLoop);
    thread rendThread(renderLoop);

    netThread.join();
    inThread.join();
    rendThread.join();

    close(sockfd);
    return 0;
}

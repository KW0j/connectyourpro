#include <winsock2.h>
#include "DsuServer.h"
#include <array>
#include <cstring>
#include <iostream>

static bool MotionReachesClient(SOCKET client, const sockaddr_in& endpoint, DsuServer& server) {
    // DSU subscription for slot zero. The client receives a snapshot and then live updates.
    const unsigned char request[] = {'D','S','U','C',0xE9,3,12,0,0x9f,0x62,0x91,0x75,1,0,0,0,2,0,16,0,1,0,0,0,0,0,0,0};
    DS4_REPORT_EX report{};
    report.Report.wAccelX = 4096;
    server.UpdateController(0, report);
    if (sendto(client, reinterpret_cast<const char*>(request), sizeof(request), 0,
               reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)) == SOCKET_ERROR) return false;
    std::array<char, 100> packet{};
    auto receive = [&](float expected, unsigned count) {
        int size = recv(client, packet.data(), static_cast<int>(packet.size()), 0);
        if (size != 100 || std::memcmp(packet.data(), "DSUS", 4) || packet[32] != count) return false;
        float acceleration;
        std::memcpy(&acceleration, &packet[76], sizeof(acceleration));
        return acceleration == expected;
    };
    if (!receive(1.f, 1)) return false;
    report.Report.wAccelX = -4096;
    server.UpdateController(0, report);
    return receive(-1.f, 2);
}
int main() {
    DsuServer server;
    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int port = 49000;
    while (port < 49100 && !server.Start(static_cast<uint16_t>(port))) ++port;
    if (port == 49100) return 1;
    endpoint.sin_port = htons(static_cast<uint16_t>(port));
    SOCKET client = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (client == INVALID_SOCKET) return 1;
    DWORD timeout = 1000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    bool ok = MotionReachesClient(client, endpoint, server);
    closesocket(client);
    server.Stop();
    if (!ok) std::cerr << "Expected two consecutive DSU packets with changing acceleration.\n";
    return ok ? 0 : 1;
}

#include <winsock2.h>
#include "DsuServer.h"
#include "InputTuning.h"
#include <array>
#include <cstring>
#include <iostream>

static bool UsbReportsDecode() {
    // Sample captured from a wired retail Pro Controller 2.
    std::array<uint8_t,64> report{0x09,0x70,0x23,0,0,0,0xd5,0x87,0x8a,0x93,0xa8,0x85,0x38,0,0,0x1e,
        0x7e,0x40,0,0x0c,0,0xd8,0x50,0,2,0x16,0x12,0,1,0xb5,0xf4,0x7f,
        0x6e,0x3a,0x45,0,0x54,0x57,0x45,0xfd,0x50,0x62,0xf2,0x0f,0x0a,1};
    UsbProMotion decoder;
    auto rest = decoder.Decode(report);
    if (!rest || std::abs(rest->accelY + 0.997f) > 0.01f || rest->pitch != 0 ||
        decoder.Decode(report) || decoder.Decode(std::span(report).first(16))) return false;
    // Identity then a known rotation on each axis, crossing the 12-bit clock wrap.
    for (int axis = 0; axis < 3; ++axis) {
        UsbProMotion rotation;
        auto encode = [&](int tick, double angle) {
            report.fill(0);
            report[0]=9; report[15]=30; report[16]=uint8_t(tick); report[17]=uint8_t(tick >> 8);
            report[20]=3; // w is implicit
            constexpr int starts[]{41,72,103};
            for (int component=0; component<3; ++component) {
                double ratio = axis == component ? std::tan(angle/2) : 0;
                auto packed = uint32_t(std::llround((ratio+1) * 0x1ffffff / 2));
                for (int bit=0; bit<25; ++bit) {
                    int pos = starts[component]+bit;
                    if (packed & (1u<<bit)) report[16+pos/8] |= uint8_t(1u<<(pos%8));
                }
            }
        };
        encode(4094,0);
        if (!rotation.Decode(report)) return false;
        encode(2,0.01);
        auto turn = rotation.Decode(report);
        double expected = 2 * 180 / std::numbers::pi;
        if (!turn || std::abs(turn->pitch - (axis==2 ? expected : 0)) > 0.01 ||
            std::abs(turn->yaw - (axis==0 ? expected : 0)) > 0.01 ||
            std::abs(turn->roll - (axis==1 ? -expected : 0)) > 0.01) return false;
    }
    return true;
}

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
    if (!receive(-1.f, 2) || packet[23] != 2) return false;
    DsuMotionSample wired{0.25f,-1.f,0.f,630.f,-320.f,92.f};
    InputTuning t;
    t.adjust(wired);
    server.UpdateController(0, report, true, &wired);
    float pitch,yaw,roll;
    if (!receive(0.25f,3) || packet[23] != 1) return false;
    std::memcpy(&pitch, &packet[88], sizeof(pitch));
    std::memcpy(&yaw,&packet[92],4);
    std::memcpy(&roll,&packet[96],4);
    // Default DSU output must preserve the v1.2.3 signs independently of the preview.
    if (pitch!=630.f || yaw!=-320.f || roll!=92.f) return false;
    report.Report.wGyroY=400;
    report.Report.wGyroZ=-800;
    auto bt=DsuServer::BluetoothMotion(report);
    t.adjust(bt);
    server.UpdateController(0, report, true, &bt, false);
    if (!receive(-1.f,4) || packet[23]!=2) return false;
    std::memcpy(&yaw,&packet[92],4);
    std::memcpy(&roll,&packet[96],4);
    if (yaw!=3.f || roll!=-6.f) return false;
    t.swapAxes=true;
    t.sensitivity=150;
    t.bias[1]=1.f;
    t.adjust(bt);
    server.UpdateController(0, report, true, &bt, false);
    if (!receive(-1.f,5) || packet[23]!=2) return false;
    std::memcpy(&yaw,&packet[92],4);
    std::memcpy(&roll,&packet[96],4);
    return yaw==-9.f && roll==3.f;
}
int main() {
    if (!UsbReportsDecode()) { std::cerr << "USB motion decoding failed\n"; return 1; }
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

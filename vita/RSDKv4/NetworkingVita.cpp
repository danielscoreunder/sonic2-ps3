// PS Vita netplay: the engine side of 2P VS, matched and relayed through the web port's Worker
#include "RetroEngine.hpp"
#if RETRO_USE_NETWORKING
#include "WsTransport.hpp"
#if defined(__3DS__) || defined(__vita__)
#include "Lobby3DS.hpp"
#endif
#include <atomic>

char networkHost[64];
char networkGame[7] = "SONIC2";
int networkPort     = 443;
int dcError         = 0;
float lastPing      = 0;
bool waitingForPing = false;

#define RELAY_HOST "sonic2-mp.danielscoreunder.workers.dev"

class NetworkSession
{
public:
    std::atomic<bool> running{ false };
    uint code = 0, partner = 0, room = 0;
    SDL_mutex *lock = SDL_CreateMutex();
    std::deque<vs::Pkt> outgoing;
    ServerPacket read_msg_, repeat;

    void write(const ServerPacket &msg, bool = false)
    {
        ServerPacket sent(msg);
        sent.player = code;
        sent.room   = room;
        StrCopy(sent.game, networkGame);
        vs::Pkt p((byte *)&sent, (byte *)&sent + sizeof(ServerPacket));
        SDL_LockMutex(lock);
        outgoing.push_back(p);
        SDL_UnlockMutex(lock);
    }

    void leave()
    {
        ServerPacket send;
        send.header = CL_LEAVE;
        vsPlaying   = false;
        write(send);
        running = false;
    }

    void quit() { leave(); }

    void handle()
    {
            switch (read_msg_.header) {
                case SV_CODES: {
                    if (vsPlaying)
                        return;
                    room = read_msg_.room;
                    if (read_msg_.data.multiData.type > 2) {
                        dcError = 3;
                        quit();
                        return;
                    }

                    if (read_msg_.data.multiData.type - 1) {
                        partner = *read_msg_.data.multiData.data;
                        Receive2PVSMatchCode(room);
                        repeat.header = 0x80;
                        return;
                    }
                    break;
                }
                case SV_NEW_PLAYER: {
                    if (partner)
                        return;
                    repeat.header = 0x80;
                    vsPlayerID    = 0;
                    partner       = read_msg_.player;
                    Receive2PVSMatchCode(room);
                    return;
                }
                case SV_DATA_VERIFIED:
                // fallthrough
                case SV_DATA: {
                    Receive2PVSData(&read_msg_.data.multiData);
                    return;
                }
                case SV_RECEIVED: {
                    if (repeat.header == CL_DATA_VERIFIED)
                        repeat.header = CL_QUERY_VERIFICATION;
                    return;
                }
                case SV_VERIFY_CLEAR: {
                    repeat.header = 0x80;
                    return;
                }
                case SV_NO_ROOM: {
                    quit();
                    dcError = 5;
                    return;
                }
                case SV_LEAVE: {
                    if (read_msg_.player != partner)
                        return;
                    quit();
                    dcError = 1;
                    return;
                }
            }
    }

    void run()
    {
        vs::WsTransport net;
        net.host   = networkHost[0] && strcmp(networkHost, "127.0.0.1") ? networkHost : RELAY_HOST;
        net.port   = 443;
        net.caPath = VS_CA_PATH;
        uint id    = 0;
        vs::randomBytes(&id, sizeof(id));
        vs::Client client(net, id);
#if defined(__3DS__) || defined(__vita__)
        lobby::configure(net, client);
#endif

        ServerPacket hello;
        hello.header = CL_REQUEST_CODE;
        hello.room   = 0x1F2F3F4F;
        room         = hello.room;
        write(hello);
        room = 0;

        uint32_t queried = 0;
        while (running) {
            std::deque<vs::Pkt> send;
            {
                SDL_LockMutex(lock);
                send.swap(outgoing);
                SDL_UnlockMutex(lock);
            }
            for (auto &p : send) client.fromEngine(p);
            client.poll(SDL_GetTicks());
#if defined(__3DS__) || defined(__vita__)
            lobby::exchange(net, client);
#endif
            while (!client.inbox.empty()) {
                vs::Pkt p = client.inbox.front();
                client.inbox.pop_front();
                memset(&read_msg_, 0, sizeof(ServerPacket));
                memcpy(&read_msg_, p.data(), p.size() < sizeof(ServerPacket) ? p.size() : sizeof(ServerPacket));
                waitingForPing = false;
                if (!code) {
                    if (read_msg_.header == SV_CODES && read_msg_.player)
                        code = read_msg_.player;
                    continue;
                }
                handle();
            }
            if (repeat.header == CL_QUERY_VERIFICATION && SDL_GetTicks() - queried >= 1000) {
                queried = SDL_GetTicks();
                write(repeat);
            }
            SDL_Delay(2);
        }
        // let a final LEAVE go out
        for (auto &p : outgoing) client.fromEngine(p);
        client.reset();
#if defined(__3DS__) || defined(__vita__)
        lobby::disconnected();
#endif
    }
};

std::shared_ptr<NetworkSession> session;
static SDL_Thread *loopThread = NULL;
static int netThread(void *)
{
    session->run();
    return 0;
}

void InitNetwork()
{
    session               = std::make_shared<NetworkSession>();
    session->repeat.header = 0x80;
}

void RunNetwork()
{
    if (loopThread) {
        DisconnectNetwork();
        InitNetwork();
    }
    session->running = true;
    // TLS needs far more stack than the default thread gets
    loopThread = SDL_CreateThreadWithStackSize(netThread, "vsnet", 256 * 1024, NULL);
}

void SendData(bool verify)
{
    ServerPacket send;
    send.header         = CL_DATA + verify;
    send.data.multiData = multiplayerDataOUT;
    session->write(send, verify);
}

void DisconnectNetwork(bool finalClose)
{
    if (session->running)
        session->leave();
    if (loopThread)
        { SDL_WaitThread(loopThread, NULL); loopThread = NULL; }

    if (finalClose) {
        if (session)
            session.reset();
    }
}

void SendServerPacket(ServerPacket &send, bool repeat) { session->write(send, repeat); }
int GetRoomCode() { return session->room; }
void SetRoomCode(int code) { session->room = code; }

void SetNetworkGameName(int *a1, const char *name) { StrCopy(networkGame, name); }
#endif
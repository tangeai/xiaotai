#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <netdb.h>
#include <sys/select.h>
#include <unistd.h>
#define closesocket close
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#endif
#include "desktop_clock.h"
#include "../../common/include/xiaotai_ntp_response.h"
#include <SDL3/SDL.h>

/* Only change this board's displayed time. Never set the host clock. */
static SDL_Thread *worker;
static SDL_AtomicInt cancelled, state, offset;
static char primary[254];

static bool query(const char *host)
{
    struct addrinfo hints = {0}, *list = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, "123", &hints, &list)) return false;
    bool ok = false;
    for (struct addrinfo *a = list; a && !SDL_GetAtomicInt(&cancelled) && !ok; a = a->ai_next) {
        SOCKET fd = socket(a->ai_family, SOCK_DGRAM, 0);
        if (fd == INVALID_SOCKET) continue;
#ifndef _WIN32
        if (fd >= FD_SETSIZE) {
            closesocket(fd);
            continue;
        }
#endif
        uint8_t request[48] = {0x23}, response[512];
        Uint64 nonce = SDL_GetTicksNS() | 1;
        memcpy(request + 40, &nonce, 8);
        if (!connect(fd, a->ai_addr, (int)a->ai_addrlen) && send(fd, (const char *)request, 48, 0) == 48) {
            for (int i = 0; i < 12 && !SDL_GetAtomicInt(&cancelled); i++) {
                fd_set fds;
                FD_ZERO(&fds);
                FD_SET(fd, &fds);
                struct timeval timeout = {0, 100000};
                int ready = select((int)fd + 1, &fds, NULL, NULL, &timeout);
                if (ready < 0) break;
                if (!ready) continue;
                int n = (int)recv(fd, (char *)response, sizeof(response), 0);
                if (n <= 0) break;
                if (!xiaotai_ntp_response_valid(response, (size_t)n, request + 40)) continue;
                Uint32 stamp;
                memcpy(&stamp, response + 40, 4);
                Sint32 delta = (Sint32)(SDL_Swap32BE(stamp) - 2208988800U - (Uint32)time(NULL));
                SDL_SetAtomicInt(&offset, delta);
                ok = true;
                break;
            }
        }
        closesocket(fd);
    }
    freeaddrinfo(list);
    return ok;
}

static int sync_clock(void *unused)
{
    (void)unused;
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) {
        SDL_SetAtomicInt(&state, -1);
        return 1;
    }
#endif
    SDL_SetAtomicInt(&state, query(primary) ? 2 : query("ntp.aliyun.com") ? 3 : -1);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}

void desktop_clock_start(const char *server)
{
    SDL_SetAtomicInt(&cancelled, 0);
    SDL_SetAtomicInt(&offset, 0);
    SDL_strlcpy(primary, *server ? server : "pool.ntp.org", sizeof(primary));
    SDL_SetAtomicInt(&state, 1);
    worker = SDL_CreateThread(sync_clock, "desktop-ntp", NULL);
    if (!worker) SDL_SetAtomicInt(&state, -1);
}
void desktop_clock_stop(void)
{
    SDL_SetAtomicInt(&cancelled, 1);
    if (worker) SDL_WaitThread(worker, NULL);
    worker = NULL;
    SDL_SetAtomicInt(&state, 0);
    SDL_SetAtomicInt(&offset, 0);
}
time_t desktop_clock_now(void) { return time(NULL) + SDL_GetAtomicInt(&offset); }
const char *desktop_clock_status(void)
{
    switch (SDL_GetAtomicInt(&state)) {
    case 1:
        return "syncing";
    case 2:
        return "primary";
    case 3:
        return "backup";
    case -1:
        return "failed, host clock";
    default:
        return "host clock";
    }
}

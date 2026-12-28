/*
 * PS5MKWii: name lookups and non-blocking sockets for online play.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * getaddrinfo: the SDK's own refuses every lookup, and the console's is in a module apps do not load. The console's resolver
 * (libSceNet) answers instead. Learned from mihawk-99's PS5_RetroArch (src/net_shims.c, GPL-3.0). IPv4 only, as the Wii is.
 *
 * Non-blocking: the console refuses fcntl(O_NONBLOCK) and ioctl(FIONBIO) on a socket with EACCES; Sony's own socket option works
 * (run 2026-12-16/11).
 *
 * WiiCompiled calls these by name (patch 0012). Nothing here is logged: WiiCompiled reports a failed lookup itself.
 */
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>

int ps5mkwii_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result);
void ps5mkwii_freeaddrinfo(struct addrinfo *info);
int ps5mkwii_set_nonblocking(int fd, int enabled);

#ifdef __PROSPERO__
int sceNetInit(void);
int sceNetPoolCreate(const char *name, int size, int flags);
int sceNetResolverCreate(const char *name, int pool, int flags);
int sceNetResolverStartNtoa(int resolver, const char *host, uint32_t *address, int timeout_us, int retries, int flags);
int sceNetResolverDestroy(int resolver);

static int net_pool = -1;

static void make_net_pool(void)
{
    (void)sceNetInit(); /* refused if something already did it, which is as good */
    net_pool = sceNetPoolCreate("ps5mkwii-dns", 16 * 1024, 0);
}

static int resolve_name(const char *host, uint32_t *address)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, make_net_pool);
    if (net_pool < 0)
        return net_pool;
    const int resolver = sceNetResolverCreate("ps5mkwii", net_pool, 0);
    if (resolver < 0)
        return resolver;
    const int status = sceNetResolverStartNtoa(resolver, host, address, 5 * 1000 * 1000, 2, 0);
    sceNetResolverDestroy(resolver);
    return status < 0 ? status : 0;
}

int ps5mkwii_set_nonblocking(int fd, int enabled)
{
    const int so_nbio = 0x1200;
    const int on = enabled ? 1 : 0;
    return setsockopt(fd, SOL_SOCKET, so_nbio, &on, sizeof(on));
}
#else
int net_compat_test_resolve(const char *host, uint32_t *address); /* tools/net-compat-check */
#define resolve_name net_compat_test_resolve
#endif

/* "192.0.2.1", in network order */
static int dotted_quad(const char *text, uint32_t *address)
{
    unsigned part[4];
    char more;
    if (sscanf(text, "%3u.%3u.%3u.%3u%c", &part[0], &part[1], &part[2], &part[3], &more) != 4)
        return 0;
    for (int i = 0; i < 4; ++i)
        if (part[i] > 255)
            return 0;
    *address = htonl(part[0] << 24 | part[1] << 16 | part[2] << 8 | part[3]);
    return 1;
}

int ps5mkwii_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result)
{
    const int flags = hints ? hints->ai_flags : 0, family = hints ? hints->ai_family : AF_UNSPEC;
    uint32_t address;
    unsigned long port = 0;
    if (!result || (!node && !service))
        return EAI_NONAME;
    *result = NULL;
    if (family != AF_UNSPEC && family != AF_INET)
        return EAI_FAMILY;
    if (service && *service)
    {
        char *end;
        port = strtoul(service, &end, 10);
        if (*end || port > 65535)
            return EAI_SERVICE; /* the game asks by number */
    }
    if (!node)
        address = htonl((flags & AI_PASSIVE) ? INADDR_ANY : INADDR_LOOPBACK);
    else if (!dotted_quad(node, &address) && ((flags & AI_NUMERICHOST) || resolve_name(node, &address) != 0))
        return EAI_NONAME;

    struct answer
    {
        struct addrinfo info;
        struct sockaddr_in in;
    } *answer = calloc(1, sizeof(*answer));
    if (!answer)
        return EAI_MEMORY;
#ifdef __FreeBSD__
    answer->in.sin_len = sizeof(answer->in);
#endif
    answer->in.sin_family = AF_INET;
    answer->in.sin_port = htons((uint16_t)port);
    answer->in.sin_addr.s_addr = address;
    answer->info.ai_family = AF_INET;
    answer->info.ai_socktype = hints ? hints->ai_socktype : 0;
    answer->info.ai_protocol = hints ? hints->ai_protocol : 0;
    answer->info.ai_addrlen = sizeof(answer->in);
    answer->info.ai_addr = (struct sockaddr *)&answer->in;
    *result = &answer->info;
    return 0;
}

/* Each answer is one allocation, its address inside it. */
void ps5mkwii_freeaddrinfo(struct addrinfo *info)
{
    free(info);
}

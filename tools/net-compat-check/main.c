/* Checks ps5/platform/net_compat.c's getaddrinfo on the build machine, with a stand-in for the console's resolver
 * (scripts/net_compat_check.sh). SPDX-License-Identifier: GPL-3.0-or-later */
#include <arpa/inet.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>

int ps5mkwii_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result);
void ps5mkwii_freeaddrinfo(struct addrinfo *info);

static int asked, failed;

int net_compat_test_resolve(const char *host, uint32_t *address)
{
    ++asked;
    if (strcmp(host, "known.example") != 0)
        return -1;
    return inet_pton(AF_INET, "198.51.100.7", address) == 1 ? 0 : -1;
}

/* want: the address and port, or "" for an error */
static void check(const char *what, const char *node, const char *service, int flags, int family, const char *want, int lookups)
{
    const struct addrinfo hints = {.ai_flags = flags, .ai_family = family, .ai_socktype = SOCK_STREAM};
    struct addrinfo *info = NULL;
    char got[64] = "", address[INET_ADDRSTRLEN];
    asked = 0;
    const int status = ps5mkwii_getaddrinfo(node, service, &hints, &info);
    if (status == 0)
    {
        const struct sockaddr_in *in = (const struct sockaddr_in *)info->ai_addr;
        inet_ntop(AF_INET, &in->sin_addr, address, sizeof(address));
        snprintf(got, sizeof(got), "%s:%u", address, ntohs(in->sin_port));
        if (in->sin_family != AF_INET || info->ai_family != AF_INET || info->ai_addrlen != sizeof(*in) || info->ai_socktype != SOCK_STREAM || info->ai_next)
            strcat(got, " (wrong fields)");
        ps5mkwii_freeaddrinfo(info);
    }
    const int ok = strcmp(got, want) == 0 && asked == lookups && (status == 0) == (*want != 0) && (status == 0 || info == NULL);
    failed += !ok;
    printf("%s %s: \"%s\", %d lookups\n", ok ? "ok  " : "FAIL", what, got, asked);
}

int main(void)
{
    check("a name", "known.example", NULL, 0, AF_INET, "198.51.100.7:0", 1);
    check("a name and a port", "known.example", "29900", 0, AF_UNSPEC, "198.51.100.7:29900", 1);
    check("an unknown name", "unknown.example", NULL, 0, AF_INET, "", 1);
    check("an address", "192.0.2.10", "80", 0, AF_INET, "192.0.2.10:80", 0);
    check("a number too large for an address", "192.0.2.256", NULL, AI_NUMERICHOST, AF_INET, "", 0);
    check("text after an address", "192.0.2.1x", NULL, AI_NUMERICHOST, AF_INET, "", 0);
    check("no name, to listen", NULL, "10", AI_PASSIVE, AF_INET, "0.0.0.0:10", 0);
    check("no name, to connect", NULL, "10", 0, AF_INET, "127.0.0.1:10", 0);
    check("a port that is not a number", "192.0.2.1", "http", 0, AF_INET, "", 0);
    check("a port too large", "192.0.2.1", "65536", 0, AF_INET, "", 0);
    check("IPv6", "known.example", NULL, 0, AF_INET6, "", 0);
    check("nothing asked", NULL, NULL, 0, AF_INET, "", 0);
    printf("%d failed\n", failed);
    return failed != 0;
}

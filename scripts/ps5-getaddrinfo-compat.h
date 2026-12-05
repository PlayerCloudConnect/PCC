/* PCC — getaddrinfo compatibility for the PS5, force-included into the WebRTC
 * build (see scripts/build-xcloud.sh).
 *
 * This console's getaddrinfo cannot accept a service string. Measured with
 * tools/xcloudprobe:
 *
 *     getaddrinfo("0.0.0.0", NULL, {AI_PASSIVE})              rc=0   OK
 *     getaddrinfo("0.0.0.0", "0",  {AI_PASSIVE|AI_NUMERICSERV}) rc=9   EAI_SERVICE
 *     getaddrinfo(NULL,      "0",  {AI_PASSIVE})              rc=9   EAI_SERVICE
 *     getaddrinfo("127.0.0.1", NULL, {AI_NUMERICHOST})        rc=0   OK
 *
 * So addresses resolve and ports do not: there is no /etc/services here, and
 * the resolver will not parse bare digits either, even when told the service
 * is numeric. libjuice passes its port as a string in all four of its
 * getaddrinfo calls - the binding socket in udp.c and remote candidates in
 * ice.c among them - so ICE cannot gather or connect without this.
 *
 * The shim tries the call as written, so nothing changes on a platform where
 * it works, and only on EAI_SERVICE resolves the host alone and writes the
 * port into the results itself. Replacing the name with a macro fixes every
 * call site in libjuice, usrsctp and libdatachannel without forking any of
 * them.
 */
#ifndef PCC_PS5_GETADDRINFO_COMPAT_H
#define PCC_PS5_GETADDRINFO_COMPAT_H

/* Pull in the real declaration before the name is taken. */
#include <arpa/inet.h>   /* htons */
#include <netdb.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/socket.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline int pcc_getaddrinfo_compat(const char *node, const char *service,
                                         const struct addrinfo *hints,
                                         struct addrinfo **res)
{
    int rc = (getaddrinfo)(node, service, hints, res);
    if (rc != EAI_SERVICE || !service) {
        return rc;
    }

    /* The service string is what it objected to. Resolve the host by itself
     * and set the port afterwards; a numeric port is all anything here uses. */
    rc = (getaddrinfo)(node, (const char *)0, hints, res);
    if (rc != 0) {
        return rc;
    }

    unsigned long port = strtoul(service, (char **)0, 10);
    if (port > 65535ul) {
        port = 0;
    }
    unsigned short net_port = htons((unsigned short)port);

    for (struct addrinfo *ai = *res; ai; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET && ai->ai_addr) {
            ((struct sockaddr_in *)(void *)ai->ai_addr)->sin_port = net_port;
        } else if (ai->ai_family == AF_INET6 && ai->ai_addr) {
            ((struct sockaddr_in6 *)(void *)ai->ai_addr)->sin6_port = net_port;
        }
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#define getaddrinfo(node, service, hints, res) \
    pcc_getaddrinfo_compat((node), (service), (hints), (res))

#endif /* PCC_PS5_GETADDRINFO_COMPAT_H */

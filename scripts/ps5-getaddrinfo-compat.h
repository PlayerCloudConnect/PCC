/* PCC — resolver compatibility for the PS5, force-included into the WebRTC
 * build (see scripts/build-xcloud.sh). Two shims: getaddrinfo, which will not
 * accept a service string, and getnameinfo, which refuses outright.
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
 * is numeric. Worse, dropping the service string to get an answer also loses
 * the ai_socktype hint - see the note in the loop below, which is the bug
 * that kept xCloud's ICE from ever connecting. libjuice passes its port as a string in all four of its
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
#include <arpa/inet.h>   /* htons, inet_ntop */
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>       /* snprintf */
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
        /* Restore the socket type the caller asked for. Dropping the service
         * string is what gets past EAI_SERVICE, but this resolver then stops
         * honouring ai_socktype and answers with a SOCK_STREAM entry - and
         * libjuice copies that into the candidate it builds. A UDP candidate
         * that says SOCK_STREAM sends down libjuice's TCP path
         * (conn_poll_send), so not one UDP packet leaves the console, the
         * server never answers a connectivity check, and ICE times out.
         *
         * It cost nine runs, because tcp_ice_write's return code is logged as
         * "Send failed, errno=%d" - -1 prints as errno=1, which reads exactly
         * like EPERM from the network stack. Measured with
         * tools/xcloudprobe/session.cpp:
         *
         *     Send failed: ret=-1, dst socktype=1 (TCP branch),
         *                  SOCK_STREAM=1 SOCK_DGRAM=2
         *
         * We asked for a socket type, so the answer has to carry it. */
        if (hints) {
            if (hints->ai_socktype) {
                ai->ai_socktype = hints->ai_socktype;
            }
            if (hints->ai_protocol) {
                ai->ai_protocol = hints->ai_protocol;
            }
        }
    }
    return 0;
}

/* The other half of the problem. This console's getnameinfo fails with EINVAL
 * (errno 22) for an ordinary numeric request, and that breaks libjuice where
 * it matters most: ice.c turns a sockaddr into a candidate's host and port
 * with it, so a failure there reads
 *
 *     juice: getnameinfo failed, errno=22
 *     juice: Failed to create host candidate
 *
 * and an agent with no host candidate of its own has nothing to offer the
 * other side. Measured with tools/xcloudprobe/session.cpp: one candidate was
 * gathered where a dual-stack socket should have produced several.
 *
 * Nothing in libjuice needs a name looked up here - every caller asks for
 * NI_NUMERICHOST - so the fallback formats the address itself. The real call
 * is tried first, so a platform where it works is untouched. */
static inline int pcc_getnameinfo_compat(const struct sockaddr *sa,
                                         socklen_t salen, char *host,
                                         socklen_t hostlen, char *serv,
                                         socklen_t servlen, int flags)
{
    int rc = (getnameinfo)(sa, salen, host, hostlen, serv, servlen, flags);
    if (rc == 0 || !sa) {
        return rc;
    }

    const void *addr;
    unsigned short port;
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *s4 = (const struct sockaddr_in *)(const void *)sa;
        addr = &s4->sin_addr;
        port = s4->sin_port;
    } else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)(const void *)sa;
        addr = &s6->sin6_addr;
        port = s6->sin6_port;
    } else {
        return rc;  /* not ours to fix */
    }

    if (host && hostlen > 0) {
        if (!inet_ntop(sa->sa_family, addr, host, (socklen_t)hostlen)) {
            return rc;
        }
    }
    if (serv && servlen > 0) {
        snprintf(serv, (size_t)servlen, "%u", (unsigned)ntohs(port));
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#define getnameinfo(sa, salen, host, hostlen, serv, servlen, flags) \
    pcc_getnameinfo_compat((sa), (salen), (host), (hostlen), (serv), \
                           (servlen), (flags))


#define getaddrinfo(node, service, hints, res) \
    pcc_getaddrinfo_compat((node), (service), (hints), (res))

#endif /* PCC_PS5_GETADDRINFO_COMPAT_H */

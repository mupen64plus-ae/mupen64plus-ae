/*
  SDL_net:  An example cross-platform network library for use with SDL
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

#include "SDLnetsys.h"
#include "SDL_net.h"

#if !defined(__USE_W32_SOCKETS)
#include <poll.h>
#endif

#if defined(__WIN32__) || defined(__WINRT__) || defined(__OS2__)
#define srandom srand
#define random  rand
#endif

struct UDP_channel {
    int numbound;
    IPaddress address[SDLNET_MAX_UDPADDRESSES];
};

/* NOTE: 'ready' and 'channel' must remain the first two members for
   mupen64plus-core's netplay.c struct __UDPSocket compatibility. */
struct _UDPsocket {
    int ready;
    SOCKET channel;
    int is_ipv6;
    IPaddress address;

    struct UDP_channel binding[SDLNET_MAX_UDPCHANNELS];

    /* For debugging purposes */
    int packetloss;
};

static void normalize_udp_address(IPaddress *dst, const IPaddress *src)
{
    SDL_memset(dst, 0, sizeof(*dst));
    dst->host = src->host;
    dst->port = src->port;
    dst->family = src->family;
    SDL_memcpy(dst->addr6, src->addr6, 16);
    dst->scope_id = src->scope_id;

    if ( dst->family == 0 || dst->family == AF_INET ) {
        dst->family = AF_INET;
        SDL_memset(dst->addr6, 0, 10);
        dst->addr6[10] = 0xff;
        dst->addr6[11] = 0xff;
        SDL_memcpy(&dst->addr6[12], &dst->host, 4);
        dst->scope_id = 0;
    }
}

static int fill_udp_sockaddr(int is_ipv6, const IPaddress *raw_addr,
                             struct sockaddr_storage *ss, socklen_t *ss_len)
{
    IPaddress addr;
    normalize_udp_address(&addr, raw_addr);
    SDL_memset(ss, 0, sizeof(*ss));

    if ( is_ipv6 ) {
        struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)ss;
        sa6->sin6_family = AF_INET6;
        SDL_memcpy(&sa6->sin6_addr, addr.addr6, 16);
        sa6->sin6_port = addr.port;
        sa6->sin6_scope_id = addr.scope_id;
        *ss_len = sizeof(*sa6);
        return 1;
    } else {
        if ( addr.family == AF_INET6 ) {
            return 0;
        }
        struct sockaddr_in *sa4 = (struct sockaddr_in *)ss;
        sa4->sin_family = AF_INET;
        sa4->sin_addr.s_addr = addr.host;
        sa4->sin_port = addr.port;
        *ss_len = sizeof(*sa4);
        return 1;
    }
}

/* Allocate/free a single UDP packet 'size' bytes long.
   The new packet is returned, or NULL if the function ran out of memory.
 */
UDPpacket *SDLNet_AllocPacket(int size)
{
    UDPpacket *packet;
    int error;

    error = 1;
    packet = (UDPpacket *)SDL_malloc(sizeof(*packet));
    if ( packet != NULL ) {
        packet->maxlen = size;
        packet->data = (Uint8 *)SDL_malloc(size);
        if ( packet->data != NULL ) {
            error = 0;
        }
    }
    if ( error ) {
        SDLNet_SetError("Out of memory");
        SDLNet_FreePacket(packet);
        packet = NULL;
    }
    return(packet);
}

int SDLNet_ResizePacket(UDPpacket *packet, int newsize)
{
    Uint8 *newdata;

    newdata = (Uint8 *)SDL_malloc(newsize);
    if ( newdata != NULL ) {
        SDL_free(packet->data);
        packet->data = newdata;
        packet->maxlen = newsize;
    }
    return(packet->maxlen);
}

void SDLNet_FreePacket(UDPpacket *packet)
{
    if ( packet ) {
        SDL_free(packet->data);
        SDL_free(packet);
    }
}

/* Allocate/Free a UDP packet vector (array of packets) of 'howmany' packets,
   each 'size' bytes long.
   A pointer to the packet array is returned, or NULL if the function ran out
   of memory.
 */
UDPpacket **SDLNet_AllocPacketV(int howmany, int size)
{
    UDPpacket **packetV;

    packetV = (UDPpacket **)SDL_malloc((howmany+1)*sizeof(*packetV));
    if ( packetV != NULL ) {
        int i;
        for ( i=0; i<howmany; ++i ) {
            packetV[i] = SDLNet_AllocPacket(size);
            if ( packetV[i] == NULL ) {
                break;
            }
        }
        packetV[i] = NULL;

        if ( i != howmany ) {
            SDLNet_SetError("Out of memory");
            SDLNet_FreePacketV(packetV);
            packetV = NULL;
        }
    }
    return(packetV);
}

void SDLNet_FreePacketV(UDPpacket **packetV)
{
    if ( packetV ) {
        int i;
        for ( i=0; packetV[i]; ++i ) {
            SDLNet_FreePacket(packetV[i]);
        }
        SDL_free(packetV);
    }
}

/* Since the UNIX/Win32/BeOS code is so different from MacOS,
   we'll just have two completely different sections here.
*/

/* Open a dual-stack UDP network socket (IPv6 with IPV6_V6ONLY=0, falling back to IPv4).
   If 'port' is non-zero, the UDP socket is bound to a fixed local port.
*/
UDPsocket SDLNet_UDP_Open(Uint16 port)
{
    UDPsocket sock = NULL;

    /* Allocate a UDP socket structure */
    sock = (UDPsocket)SDL_malloc(sizeof(*sock));
    if ( sock == NULL ) {
        SDLNet_SetError("Out of memory");
        goto error_return;
    }
    SDL_memset(sock, 0, sizeof(*sock));
    sock->channel = INVALID_SOCKET;

    /* Prefer a dual-stack IPv6 UDP socket so both IPv4 and IPv6 destinations work */
    sock->channel = socket(AF_INET6, SOCK_DGRAM, 0);
    if ( sock->channel != INVALID_SOCKET ) {
        struct sockaddr_in6 sa6;
        socklen_t sock_len;
        int off = 0;

        if ( setsockopt(sock->channel, IPPROTO_IPV6, IPV6_V6ONLY,
                        (char *)&off, sizeof(off)) == 0 ) {
#ifdef IPV6_TCLASS
            int tclass = 32 << 2; /* CS4 DSCP for real-time netplay traffic */
            setsockopt(sock->channel, IPPROTO_IPV6, IPV6_TCLASS,
                       (char *)&tclass, sizeof(tclass));
#endif
            SDL_memset(&sa6, 0, sizeof(sa6));
            sa6.sin6_family = AF_INET6;
            sa6.sin6_addr = in6addr_any;
            sa6.sin6_port = htons(port);

            if ( bind(sock->channel, (struct sockaddr *)&sa6, sizeof(sa6)) != SOCKET_ERROR ) {
                sock_len = sizeof(sa6);
                if ( getsockname(sock->channel, (struct sockaddr *)&sa6, &sock_len) < 0 ) {
                    SDLNet_SetError("Couldn't get socket address");
                    goto error_return;
                }
                sock->is_ipv6 = 1;
                sock->address.family = AF_INET6;
                SDL_memcpy(sock->address.addr6, &sa6.sin6_addr, 16);
                sock->address.port = sa6.sin6_port;
                sock->address.scope_id = sa6.sin6_scope_id;
            } else {
                closesocket(sock->channel);
                sock->channel = INVALID_SOCKET;
            }
        } else {
            closesocket(sock->channel);
            sock->channel = INVALID_SOCKET;
        }
    }

    if ( sock->channel == INVALID_SOCKET ) {
        struct sockaddr_in sock_addr;
        socklen_t sock_len;

        /* Fallback to IPv4-only UDP socket */
        sock->channel = socket(AF_INET, SOCK_DGRAM, 0);
        if ( sock->channel == INVALID_SOCKET ) {
            SDLNet_SetError("Couldn't create socket");
            goto error_return;
        }

        SDL_memset(&sock_addr, 0, sizeof(sock_addr));
        sock_addr.sin_family = AF_INET;
        sock_addr.sin_addr.s_addr = INADDR_ANY;
        sock_addr.sin_port = htons(port);

        if ( bind(sock->channel, (struct sockaddr *)&sock_addr,
                sizeof(sock_addr)) == SOCKET_ERROR ) {
            SDLNet_SetError("Couldn't bind to local port");
            goto error_return;
        }

        sock_len = sizeof(sock_addr);
        if ( getsockname(sock->channel, (struct sockaddr *)&sock_addr, &sock_len) < 0 ) {
            SDLNet_SetError("Couldn't get socket address");
            goto error_return;
        }

        sock->is_ipv6 = 0;
        sock->address.family = AF_INET;
        sock->address.host = sock_addr.sin_addr.s_addr;
        sock->address.port = sock_addr.sin_port;
        sock->address.addr6[10] = 0xff;
        sock->address.addr6[11] = 0xff;
        SDL_memcpy(&sock->address.addr6[12], &sock->address.host, 4);
    }

#ifdef SO_BROADCAST
    /* Allow LAN broadcasts with the socket */
    { int yes = 1;
        setsockopt(sock->channel, SOL_SOCKET, SO_BROADCAST, (char*)&yes, sizeof(yes));
    }
#endif
#if defined(IP_ADD_MEMBERSHIP)
    if ( !sock->is_ipv6 ) {
        struct ip_mreq g;

        g.imr_multiaddr.s_addr = inet_addr("224.0.0.1");
        g.imr_interface.s_addr = INADDR_ANY;
        setsockopt(sock->channel, IPPROTO_IP, IP_ADD_MEMBERSHIP,
               (char*)&g, sizeof(g));
    }
#endif

    /* The socket is ready */
    return(sock);

error_return:
    SDLNet_UDP_Close(sock);
    return(NULL);
}

void SDLNet_UDP_SetPacketLoss(UDPsocket sock, int percent)
{
    /* FIXME: We may want this behavior to be reproducible
          but there isn't a portable reentrant random
          number generator with good randomness.
    */
    srandom(time(NULL));

    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    sock->packetloss = percent;
}

/* Verify that the channel is in the valid range */
static int ValidChannel(int channel)
{
    if ( (channel < 0) || (channel >= SDLNET_MAX_UDPCHANNELS) ) {
        SDLNet_SetError("Invalid channel");
        return(0);
    }
    return(1);
}

/* Bind the address 'address' to the requested channel on the UDP socket.
   If the channel is -1, then the first unbound channel that has not yet
   been bound to the maximum number of addresses will be bound with
   the given address as it's primary address.
   If the channel is already bound, this new address will be added to the
   list of valid source addresses for packets arriving on the channel.
   If the channel is not already bound, then the address becomes the primary
   address, to which all outbound packets on the channel are sent.
   This function returns the channel which was bound, or -1 on error.
*/
int SDLNet_UDP_Bind(UDPsocket sock, int channel, const IPaddress *address)
{
    struct UDP_channel *binding;
    IPaddress normalized;

    if ( sock == NULL ) {
        SDLNet_SetError("Passed a NULL socket");
        return(-1);
    }
    if ( address == NULL || (address->family == 0 && address->host == INADDR_NONE) ) {
        SDLNet_SetError("Invalid UDP bind address");
        return(-1);
    }

    normalize_udp_address(&normalized, address);
    if ( !sock->is_ipv6 && normalized.family == AF_INET6 ) {
        SDLNet_SetError("Cannot bind IPv6 address on IPv4-only UDP socket");
        return(-1);
    }

    if ( channel == -1 ) {
        for ( channel=0; channel < SDLNET_MAX_UDPCHANNELS; ++channel ) {
            binding = &sock->binding[channel];
            if ( binding->numbound < SDLNET_MAX_UDPADDRESSES ) {
                break;
            }
        }
    } else {
        if ( ! ValidChannel(channel) ) {
            return(-1);
        }
        binding = &sock->binding[channel];
    }
    if ( binding->numbound == SDLNET_MAX_UDPADDRESSES ) {
        SDLNet_SetError("No room for new addresses");
        return(-1);
    }
    binding->address[binding->numbound++] = normalized;
    return(channel);
}

/* Unbind all addresses from the given channel */
void SDLNet_UDP_Unbind(UDPsocket sock, int channel)
{
    if ( (channel >= 0) && (channel < SDLNET_MAX_UDPCHANNELS) ) {
        sock->binding[channel].numbound = 0;
    }
}

/* Get the primary IP address of the remote system associated with the
   socket and channel.
   If the channel is not bound, this function returns NULL.
 */
IPaddress *SDLNet_UDP_GetPeerAddress(UDPsocket sock, int channel)
{
    IPaddress *address;

    address = NULL;
    switch (channel) {
        case -1:
            /* Return the actual address of the socket */
            address = &sock->address;
            break;
        default:
            /* Return the address of the bound channel */
            if ( ValidChannel(channel) &&
                (sock->binding[channel].numbound > 0) ) {
                address = &sock->binding[channel].address[0];
            }
            break;
    }
    return(address);
}

/* Send a vector of packets to the the channels specified within the packet.
   If the channel specified in the packet is -1, the packet will be sent to
   the address in the 'src' member of the packet.
   Each packet will be updated with the status of the packet after it has
   been sent, -1 if the packet send failed.
   This function returns the number of packets sent.
*/
int SDLNet_UDP_SendV(UDPsocket sock, UDPpacket **packets, int npackets)
{
    int numsent, i, j;
    struct UDP_channel *binding;
    int status;
    socklen_t sock_len;
    struct sockaddr_storage sock_addr;

    if ( sock == NULL ) {
        SDLNet_SetError("Passed a NULL socket");
        return(0);
    }

    numsent = 0;
    for ( i=0; i<npackets; ++i )
    {
        /* Simulate packet loss, if desired */
        if (sock->packetloss) {
            if ((random()%100) <= sock->packetloss) {
                packets[i]->status = packets[i]->len;
                ++numsent;
                continue;
            }
        }

        /* if channel is < 0, then use address specified in packet */

        if ( packets[i]->channel < 0 )
        {
            if ( fill_udp_sockaddr(sock->is_ipv6, &packets[i]->address, &sock_addr, &sock_len) ) {
                status = sendto(sock->channel,
                        packets[i]->data, packets[i]->len, 0,
                        (struct sockaddr *)&sock_addr, sock_len);
                if ( status >= 0 )
                {
                    packets[i]->status = status;
                    ++numsent;
                }
            }
        }
        else
        {
            /* Send to each of the bound addresses on the channel */
#ifdef DEBUG_NET
            printf("SDLNet_UDP_SendV sending packet to channel = %d\n", packets[i]->channel );
#endif

            binding = &sock->binding[packets[i]->channel];

            for ( j=binding->numbound-1; j>=0; --j )
            {
                if ( fill_udp_sockaddr(sock->is_ipv6, &binding->address[j], &sock_addr, &sock_len) ) {
                    status = sendto(sock->channel,
                            packets[i]->data, packets[i]->len, 0,
                            (struct sockaddr *)&sock_addr, sock_len);
                    if ( status >= 0 )
                    {
                        packets[i]->status = status;
                        ++numsent;
                    }
                }
            }
        }
    }

    return(numsent);
}

int SDLNet_UDP_Send(UDPsocket sock, int channel, UDPpacket *packet)
{
    /* This is silly, but... */
    packet->channel = channel;
    return(SDLNet_UDP_SendV(sock, &packet, 1));
}

/* Returns true if a socket has data available for reading right now */
static int SocketReady(SOCKET sock)
{
    int retval = 0;

#if !defined(__USE_W32_SOCKETS)
    struct pollfd pfd;
    do {
        SDLNet_SetLastError(0);
        pfd.fd = sock;
        pfd.events = POLLIN;
        pfd.revents = 0;
        retval = poll(&pfd, 1, 0);
    } while ( retval < 0 && SDLNet_GetLastError() == EINTR );

    return (retval > 0 && (pfd.revents & POLLIN) != 0);
#else
    struct timeval tv;
    fd_set mask;

    do {
        SDLNet_SetLastError(0);
        FD_ZERO(&mask);
        FD_SET(sock, &mask);
        tv.tv_sec = 0;
        tv.tv_usec = 0;
        retval = select(sock+1, &mask, NULL, NULL, &tv);
    } while ( SDLNet_GetLastError() == EINTR );

    return(retval == 1);
#endif
}

/* Receive a vector of pending packets from the UDP socket.
   The returned packets contain the source address and the channel they arrived
   on.  If they did not arrive on a bound channel, the channel will be set
   to -1.
   This function returns the number of packets read from the network, or -1
   on error.  This function does not block, so can return 0 packets pending.
*/
int SDLNet_UDP_RecvV(UDPsocket sock, UDPpacket **packets)
{
    int numrecv, i, j;
    struct UDP_channel *binding;
    socklen_t sock_len;
    struct sockaddr_storage sock_addr;

    if ( sock == NULL ) {
        return(0);
    }

    numrecv = 0;
    while ( packets[numrecv] && SocketReady(sock->channel) )
    {
        UDPpacket *packet;

        packet = packets[numrecv];

        sock_len = sizeof(sock_addr);
        packet->status = recvfrom(sock->channel,
                packet->data, packet->maxlen, 0,
                (struct sockaddr *)&sock_addr,
                        &sock_len);
        if ( packet->status >= 0 ) {
            packet->len = packet->status;
            SDL_memset(&packet->address, 0, sizeof(packet->address));

            if ( sock_addr.ss_family == AF_INET6 ) {
                struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&sock_addr;
                packet->address.port = sa6->sin6_port;
                if ( IN6_IS_ADDR_V4MAPPED(&sa6->sin6_addr) ) {
                    packet->address.family = AF_INET;
                    SDL_memcpy(&packet->address.host, &sa6->sin6_addr.s6_addr[12], 4);
                    SDL_memcpy(packet->address.addr6, &sa6->sin6_addr, 16);
                } else {
                    packet->address.family = AF_INET6;
                    SDL_memcpy(packet->address.addr6, &sa6->sin6_addr, 16);
                    packet->address.scope_id = sa6->sin6_scope_id;
                }
            } else if ( sock_addr.ss_family == AF_INET ) {
                struct sockaddr_in *sa4 = (struct sockaddr_in *)&sock_addr;
                packet->address.family = AF_INET;
                packet->address.host = sa4->sin_addr.s_addr;
                packet->address.port = sa4->sin_port;
                packet->address.addr6[10] = 0xff;
                packet->address.addr6[11] = 0xff;
                SDL_memcpy(&packet->address.addr6[12], &sa4->sin_addr.s_addr, 4);
            }

            packet->channel = -1;

            for (i=(SDLNET_MAX_UDPCHANNELS-1); i>=0; --i )
            {
                binding = &sock->binding[i];

                for ( j=binding->numbound-1; j>=0; --j )
                {
                    if ( (memcmp(packet->address.addr6, binding->address[j].addr6, 16) == 0) &&
                         (packet->address.port == binding->address[j].port) )
                    {
                        packet->channel = i;
                        goto foundit; /* break twice */
                    }
                }
            }
foundit:
            ++numrecv;
        }
        else
        {
            packet->len = 0;
        }
    }

    sock->ready = 0;

    return(numrecv);
}

/* Receive a single packet from the UDP socket.
   The returned packet contains the source address and the channel it arrived
   on.  If it did not arrive on a bound channel, the the channel will be set
   to -1.
   This function returns the number of packets read from the network, or -1
   on error.  This function does not block, so can return 0 packets pending.
*/
int SDLNet_UDP_Recv(UDPsocket sock, UDPpacket *packet)
{
    UDPpacket *packets[2];

    /* Receive a packet array of 1 */
    packets[0] = packet;
    packets[1] = NULL;
    return(SDLNet_UDP_RecvV(sock, packets));
}

/* Close a UDP network socket */
void SDLNet_UDP_Close(UDPsocket sock)
{
    if ( sock != NULL ) {
        if ( sock->channel != INVALID_SOCKET ) {
            closesocket(sock->channel);
        }
        SDL_free(sock);
    }
}

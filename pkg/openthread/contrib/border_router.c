/*
 * SPDX-FileCopyrightText: 2026 Inria
 * SPDX-License-Identifier: LGPL-2.1-only
 */

/**
 * @{
 * @ingroup     net
 * @file
 * @brief       OpenThread border router over ethos
 *
 * The node bridges the IPv6 datagrams between the Thread network and an
 * ethos link to a host, as `gnrc_border_router` with the `ethos_uhcpd.py`
 * or `start_network.sh` tools of the host:
 *
 * - the host routes the prefix to `fe80::2` on its tap interface: the node
 *   answers the neighbor solicitations of `fe80::2` on the ethos link;
 * - the prefix is requested with UHCP (port 12345) and published in the
 *   Thread Network Data as an on-mesh prefix with SLAAC and a default route:
 *   the Thread nodes get an address in it and route off-mesh traffic to the
 *   border router;
 * - the datagrams of the host are given to OpenThread (otIp6Send), the
 *   datagrams OpenThread gives to the host (otIp6SetReceiveCallback) are sent
 *   on the ethos link, except link-local and mesh-local ones.
 *
 * With `openthread_srp_server`, the node is the SRP server of the Thread
 * network and advertises the registered services with mDNS on the ethos link
 * (advertising proxy of OpenThread): the ethos link is the infrastructure
 * interface of OpenThread, with mDNS on UDP port 5353 of `fe80::2`. The
 * routing manager of OpenThread is not enabled: the prefix is the one of
 * UHCP.
 *
 * stdio is multiplexed on the same link (stdio_ethos).
 *
 * @author      Alexandre Abadie <alexandre.abadie@inria.fr>
 * @}
 */

#include <errno.h>
#include <string.h>

#include "byteorder.h"
#include "ethos.h"
#include "ethos_params.h"
#include "event.h"
#include "iolist.h"
#include "net/ethertype.h"
#include "net/inet_csum.h"
#include "net/netdev.h"
#include "ztimer.h"

#include "openthread/border_router.h"
#include "openthread/ip6.h"
#include "openthread/message.h"
#include "openthread/thread.h"
#if IS_USED(MODULE_OPENTHREAD_SRP_SERVER)
#include "openthread/border_routing.h"
#include "openthread/platform/infra_if.h"
#include "openthread/platform/mdns_socket.h"
#include "openthread/srp_server.h"
#endif
#include "ot.h"

#define ENABLE_DEBUG 0
#include "debug.h"

#define ETH_HDR_LEN         (14U)
#define IPV6_HDR_LEN        (40U)
#define IPV6_MTU            (1280U)
#define PROTO_UDP           (17U)
#define PROTO_ICMPV6        (58U)
#define ICMPV6_NS           (135U)
#define ICMPV6_NA           (136U)
#define UHCP_PORT           (12345U)
#define UHCP_MAGIC          (0x55484350UL)
#define UHCP_REQ            (0U)
#define UHCP_PUSH           (1U)
#define UHCP_PERIOD_MS      (10U * MS_PER_SEC)
#define MDNS_PORT           (5353U)
#define UDP_HDR_LEN         (8U)
/* index of the ethos link, the infrastructure interface of OpenThread */
#define INFRA_IF_INDEX      (1U)

/* used by stdio_ethos */
ethos_t ethos;

static uint8_t _inbuf[2048];
static uint8_t _frame[ETH_HDR_LEN + IPV6_MTU];
static uint8_t _host_mac[6];
static bool _host_mac_known;
static bool _prefix_set;
static ztimer_t _uhcp_timer;

/* address of the node on the ethos link, the next hop of the host */
static const uint8_t _ll_addr[16] = { 0xfe, 0x80, [15] = 0x02 };
/* UHCP servers */
static const uint8_t _uhcp_group[16] = { 0xff, 0x15, [14] = 0xab, [15] = 0xcd };

static void _ethos_isr_handler(event_t *event);
static void _uhcp_handler(event_t *event);

static event_t _ev_ethos_isr = { .handler = _ethos_isr_handler };
static event_t _ev_uhcp = { .handler = _uhcp_handler };

#if IS_USED(MODULE_OPENTHREAD_SRP_SERVER)
static void _mdns_loopback_handler(event_t *event);

static event_t _ev_mdns_loopback = { .handler = _mdns_loopback_handler };
/* mDNS group */
static const uint8_t _mdns_group[16] = { 0xff, 0x02, [15] = 0xfb };
static bool _mdns_listening;
/* the mDNS messages that the node sends to itself (multicast loopback),
 * given back to OpenThread from the event queue */
static otMessageQueue _mdns_loopback_multicast;
static otMessageQueue _mdns_loopback_unicast;
#endif

static bool _is_link_local(const uint8_t *addr)
{
    /* fe80::/10 or a multicast address with a scope up to link-local */
    return ((addr[0] == 0xfe) && ((addr[1] & 0xc0) == 0x80))
           || ((addr[0] == 0xff) && ((addr[1] & 0x0f) <= 2));
}

static bool _is_mesh_local(const uint8_t *addr)
{
    const otMeshLocalPrefix *prefix = otThreadGetMeshLocalPrefix(openthread_get_instance());

    return (prefix != NULL) && !memcmp(addr, prefix->m8, sizeof(prefix->m8));
}

/* multicast address with a scope up to realm-local: the Thread network */
static bool _is_mesh_multicast(const uint8_t *addr)
{
    return (addr[0] == 0xff) && ((addr[1] & 0x0f) <= 3);
}

/* @p addr is a unicast address of the node */
static bool _is_own_address(const uint8_t *addr)
{
    otIp6Address ip6;

    memcpy(ip6.mFields.m8, addr, sizeof(ip6.mFields.m8));
    return otIp6HasUnicastAddress(openthread_get_instance(), &ip6);
}

/* the node routes the datagram between the host and the Thread network:
 * decrement its hop limit, false if it expired */
static bool _decrement_hop_limit(uint8_t *ip)
{
    if (ip[7] <= 1) {
        return false;
    }
    ip[7]--;
    return true;
}

static uint16_t _upper_csum(const uint8_t *ip, const uint8_t *payload, uint16_t len,
                            uint8_t proto)
{
    uint8_t pseudo[8] = { 0 };
    uint16_t sum;

    pseudo[2] = len >> 8;
    pseudo[3] = len & 0xff;
    pseudo[7] = proto;
    sum = inet_csum(0, &ip[8], 32);                 /* source and destination */
    sum = inet_csum(sum, pseudo, sizeof(pseudo));
    sum = inet_csum(sum, payload, len);
    return ~sum;
}

/* write the Ethernet and IPv6 headers in _frame, @p len is the payload */
static void _ipv6_header(const uint8_t *dst_mac, const uint8_t *dst, uint16_t len,
                         uint8_t proto, uint8_t hop_limit)
{
    uint8_t *ip = &_frame[ETH_HDR_LEN];

    memcpy(&_frame[0], dst_mac, 6);
    memcpy(&_frame[6], ethos.mac_addr, 6);
    _frame[12] = ETHERTYPE_IPV6 >> 8;
    _frame[13] = ETHERTYPE_IPV6 & 0xff;

    memset(ip, 0, IPV6_HDR_LEN);
    ip[0] = 0x60;
    ip[4] = len >> 8;
    ip[5] = len & 0xff;
    ip[6] = proto;
    ip[7] = hop_limit;
    memcpy(&ip[8], _ll_addr, 16);
    memcpy(&ip[24], dst, 16);
}

static void _send_frame(size_t len)
{
    iolist_t iol = { .iol_base = _frame, .iol_len = len };

    ethos.netdev.driver->send(&ethos.netdev, &iol);
}

static void _multicast_mac(uint8_t *mac, const uint8_t *addr)
{
    mac[0] = 0x33;
    mac[1] = 0x33;
    memcpy(&mac[2], &addr[12], 4);
}

/* neighbor advertisement of fe80::2 to the host */
static void _send_na(const uint8_t *ns_ip)
{
    static const uint8_t all_nodes[16] = { 0xff, 0x02, [15] = 0x01 };
    uint8_t src[16];
    bool unspecified = true;
    uint8_t dst_mac[6];

    /* the reply is built in the buffer of the solicitation */
    memcpy(src, &ns_ip[8], sizeof(src));
    for (unsigned i = 0; i < sizeof(src); i++) {
        unspecified &= (src[i] == 0);
    }
    const uint8_t *dst = unspecified ? all_nodes : src;

    if (unspecified || !_host_mac_known) {
        _multicast_mac(dst_mac, dst);
    }
    else {
        memcpy(dst_mac, _host_mac, 6);
    }

    /* type, code, checksum, flags, target, target link-layer address option */
    uint8_t *icmp = &_frame[ETH_HDR_LEN + IPV6_HDR_LEN];
    uint16_t len = 4 + 4 + 16 + 8;

    _ipv6_header(dst_mac, dst, len, PROTO_ICMPV6, 255);
    memset(icmp, 0, len);
    icmp[0] = ICMPV6_NA;
    /* router, solicited (unless unspecified source), override */
    icmp[4] = 0x80 | (unspecified ? 0 : 0x40) | 0x20;
    memcpy(&icmp[8], _ll_addr, 16);
    icmp[24] = 2;   /* target link-layer address */
    icmp[25] = 1;
    memcpy(&icmp[26], ethos.mac_addr, 6);
    uint16_t csum = _upper_csum(&_frame[ETH_HDR_LEN], icmp, len, PROTO_ICMPV6);

    icmp[2] = csum >> 8;
    icmp[3] = csum & 0xff;
    _send_frame(ETH_HDR_LEN + IPV6_HDR_LEN + len);
}

/* UHCP request of a /64 prefix to the UHCP servers of the link */
static void _send_uhcp_req(void)
{
    uint8_t dst_mac[6];
    uint8_t *udp = &_frame[ETH_HDR_LEN + IPV6_HDR_LEN];
    uint16_t len = 8 + 6;

    _multicast_mac(dst_mac, _uhcp_group);
    _ipv6_header(dst_mac, _uhcp_group, len, PROTO_UDP, 64);
    memset(udp, 0, len);
    udp[0] = UHCP_PORT >> 8;
    udp[1] = UHCP_PORT & 0xff;
    udp[2] = UHCP_PORT >> 8;
    udp[3] = UHCP_PORT & 0xff;
    udp[4] = len >> 8;
    udp[5] = len & 0xff;
    /* magic, version and type, prefix length */
    byteorder_htobebufl(&udp[8], UHCP_MAGIC);
    udp[12] = (0 << 4) | UHCP_REQ;
    udp[13] = 64;
    uint16_t csum = _upper_csum(&_frame[ETH_HDR_LEN], udp, len, PROTO_UDP);

    udp[6] = csum >> 8;
    udp[7] = csum & 0xff;
    _send_frame(ETH_HDR_LEN + IPV6_HDR_LEN + len);
}

static void _set_prefix(const uint8_t *prefix, uint8_t prefix_len)
{
    otInstance *ot = openthread_get_instance();
    otBorderRouterConfig config;
    char str[OT_IP6_PREFIX_STRING_SIZE];

    memset(&config, 0, sizeof(config));
    memcpy(config.mPrefix.mPrefix.mFields.m8, prefix, (prefix_len + 7) / 8);
    config.mPrefix.mLength = prefix_len;
    config.mPreference = OT_ROUTE_PREFERENCE_MED;
    config.mPreferred = true;
    config.mSlaac = true;
    config.mDefaultRoute = true;
    config.mOnMesh = true;
    config.mStable = true;

    otIp6PrefixToString(&config.mPrefix, str, sizeof(str));
    if ((otBorderRouterAddOnMeshPrefix(ot, &config) != OT_ERROR_NONE)
        || (otBorderRouterRegister(ot) != OT_ERROR_NONE)) {
        printf("openthread_br: cannot publish the prefix %s\n", str);
        return;
    }
    printf("openthread_br: prefix %s published\n", str);
    _prefix_set = true;
}

static void _handle_uhcp(const uint8_t *udp, uint16_t len)
{
    const uint8_t *uhcp = &udp[8];

    if ((len < 8 + 6) || (byteorder_bebuftohl(uhcp) != UHCP_MAGIC)
        || ((uhcp[4] & 0x0f) != UHCP_PUSH)) {
        return;
    }
    uint8_t prefix_len = uhcp[5];

    if ((prefix_len != 64) || (len < 8 + 6 + prefix_len / 8) || _prefix_set) {
        return;
    }
    _set_prefix(&uhcp[6], prefix_len);
}

#if IS_USED(MODULE_OPENTHREAD_SRP_SERVER)
/* mDNS message of the host, to ff02::fb or fe80::2 */
static void _handle_mdns(const uint8_t *ip, const uint8_t *udp, uint16_t len)
{
    otInstance *ot = openthread_get_instance();
    uint16_t udp_len = byteorder_bebuftohs(&udp[4]);
    otPlatMdnsAddressInfo info;

    if (!_mdns_listening || (udp_len <= UDP_HDR_LEN) || (udp_len > len)) {
        return;
    }
    otMessage *msg = otIp6NewMessage(ot, NULL);

    if (msg == NULL) {
        DEBUG("openthread_br: no message buffer for mDNS\n");
        return;
    }
    if (otMessageAppend(msg, &udp[UDP_HDR_LEN], udp_len - UDP_HDR_LEN) != OT_ERROR_NONE) {
        otMessageFree(msg);
        return;
    }
    memset(&info, 0, sizeof(info));
    memcpy(info.mAddress.mFields.m8, &ip[8], sizeof(info.mAddress.mFields.m8));
    info.mPort = byteorder_bebuftohs(&udp[0]);
    info.mInfraIfIndex = INFRA_IF_INDEX;
    /* OpenThread frees the message */
    otPlatMdnsHandleReceive(ot, msg, ip[24] != 0xff, &info);
}
#endif

/* UDP datagram of the host to the node on the ethos link */
static void _handle_udp(const uint8_t *ip, const uint8_t *udp, uint16_t len)
{
    uint16_t dst_port = byteorder_bebuftohs(&udp[2]);

    (void)ip;
    if (dst_port == UHCP_PORT) {
        _handle_uhcp(udp, len);
    }
#if IS_USED(MODULE_OPENTHREAD_SRP_SERVER)
    else if (dst_port == MDNS_PORT) {
        _handle_mdns(ip, udp, len);
    }
#endif
}

/* IPv6 datagram of the host */
static void _handle_ipv6(uint8_t *ip, size_t len)
{
    uint16_t payload_len = byteorder_bebuftohs(&ip[4]);
    uint8_t proto = ip[6];
    const uint8_t *dst = &ip[24];
    uint8_t *payload = &ip[IPV6_HDR_LEN];

    if ((len < IPV6_HDR_LEN) || ((ip[0] >> 4) != 6)
        || (IPV6_HDR_LEN + payload_len > len)) {
        return;
    }

    if (_is_link_local(dst)) {
        if ((proto == PROTO_ICMPV6) && (payload_len >= 24) && (payload[0] == ICMPV6_NS)
            && !memcmp(&payload[8], _ll_addr, 16)) {
            _send_na(ip);
        }
        else if ((proto == PROTO_UDP) && (payload_len >= UDP_HDR_LEN)) {
            _handle_udp(ip, payload, payload_len);
        }
        return;
    }
    /* routed to the Thread network, unless the node is the destination */
    if (!_is_own_address(dst) && !_decrement_hop_limit(ip)) {
        return;
    }

    otInstance *ot = openthread_get_instance();
    otMessage *msg = otIp6NewMessage(ot, NULL);

    if (msg == NULL) {
        DEBUG("openthread_br: no message buffer\n");
        return;
    }
    if (otMessageAppend(msg, ip, IPV6_HDR_LEN + payload_len) != OT_ERROR_NONE) {
        otMessageFree(msg);
        return;
    }
    /* otIp6Send() frees the message */
    otIp6Send(ot, msg);
}

static void _ethos_rx(void)
{
    netdev_t *netdev = &ethos.netdev;
    /* one frame: without buffer, ethos gives the size of all the buffered
     * bytes (escaped, several frames), not the size of the frame */
    int len = netdev->driver->recv(netdev, _frame, sizeof(_frame), NULL);

    /* errors (frame too long, dropped by ethos) and hello frames too */
    if ((len < (int)(ETH_HDR_LEN + IPV6_HDR_LEN))
        || (byteorder_bebuftohs(&_frame[12]) != ETHERTYPE_IPV6)) {
        return;
    }
    memcpy(_host_mac, &_frame[6], 6);
    _host_mac_known = true;
    _handle_ipv6(&_frame[ETH_HDR_LEN], len - ETH_HDR_LEN);
}

static void _ethos_isr_handler(event_t *event)
{
    (void)event;
    ethos.netdev.driver->isr(&ethos.netdev);
}

static void _ethos_cb(netdev_t *netdev, netdev_event_t event)
{
    (void)netdev;
    switch (event) {
    case NETDEV_EVENT_ISR:
        event_post(openthread_get_evq(), &_ev_ethos_isr);
        break;
    case NETDEV_EVENT_RX_COMPLETE:
        _ethos_rx();
        break;
    case NETDEV_EVENT_LINK_UP:
        /* the host answered the hello: ask the prefix now */
        event_post(openthread_get_evq(), &_ev_uhcp);
        break;
    default:
        break;
    }
}

/* IPv6 datagram that OpenThread gives to the host: not the ones to the
 * Thread network, nor to the node itself (OpenThread gives the datagrams to
 * the node it doesn't handle, they would come back from the host), the hop
 * limit of the routed ones is decremented */
static void _ot_receive(otMessage *msg, void *ctx)
{
    (void)ctx;
    uint16_t len = otMessageGetLength(msg);
    uint8_t *ip = &_frame[ETH_HDR_LEN];

    if ((len >= IPV6_HDR_LEN) && (len <= IPV6_MTU) && _host_mac_known
        && (otMessageRead(msg, 0, ip, len) == len)
        && !_is_link_local(&ip[24]) && !_is_mesh_local(&ip[24])
        && !_is_mesh_multicast(&ip[24]) && !_is_own_address(&ip[24])
        && (_is_own_address(&ip[8]) || _decrement_hop_limit(ip))) {
        memcpy(&_frame[0], _host_mac, 6);
        memcpy(&_frame[6], ethos.mac_addr, 6);
        _frame[12] = ETHERTYPE_IPV6 >> 8;
        _frame[13] = ETHERTYPE_IPV6 & 0xff;
        _send_frame(ETH_HDR_LEN + len);
    }
    otMessageFree(msg);
}

static void _uhcp_handler(event_t *event)
{
    (void)event;
    if (!_prefix_set) {
        _send_uhcp_req();
        ztimer_set(ZTIMER_MSEC, &_uhcp_timer, UHCP_PERIOD_MS);
    }
}

static void _uhcp_timer_cb(void *arg)
{
    (void)arg;
    event_post(openthread_get_evq(), &_ev_uhcp);
}

#if IS_USED(MODULE_OPENTHREAD_SRP_SERVER)
/* infrastructure interface: the ethos link, the node is fe80::2 on it */
bool otPlatInfraIfHasAddress(otInstance *instance, uint32_t if_index, const otIp6Address *addr)
{
    (void)instance;
    return (if_index == INFRA_IF_INDEX) && !memcmp(addr->mFields.m8, _ll_addr, sizeof(_ll_addr));
}

/* the routing manager of OpenThread is not enabled (the prefix is the one of
 * UHCP): OpenThread sends no Router Solicitations nor Advertisements */
otError otPlatInfraIfSendIcmp6Nd(otInstance *instance, uint32_t if_index,
                                 const otIp6Address *dst, const uint8_t *buf, uint16_t len)
{
    (void)instance;
    (void)if_index;
    (void)dst;
    (void)buf;
    (void)len;
    return OT_ERROR_FAILED;
}

otError otPlatInfraIfDiscoverNat64Prefix(otInstance *instance, uint32_t if_index)
{
    (void)instance;
    (void)if_index;
    return OT_ERROR_NOT_IMPLEMENTED;
}

otError otPlatGetInfraIfLinkLayerAddress(otInstance *instance, uint32_t if_index,
                                         otPlatInfraIfLinkLayerAddress *addr)
{
    (void)instance;
    (void)if_index;
    memcpy(addr->mAddress, ethos.mac_addr, sizeof(ethos.mac_addr));
    addr->mLength = sizeof(ethos.mac_addr);
    return OT_ERROR_NONE;
}

/* mDNS socket on the ethos link: fe80::2 is the only address of the node */
otError otPlatMdnsSetListeningEnabled(otInstance *instance, bool enable, uint32_t if_index)
{
    otIp6Address addr;

    _mdns_listening = enable;
    otPlatMdnsHandleHostAddressRemoveAll(instance, if_index);
    if (enable) {
        memcpy(addr.mFields.m8, _ll_addr, sizeof(_ll_addr));
        otPlatMdnsHandleHostAddressEvent(instance, &addr, true, if_index);
    }
    return OT_ERROR_NONE;
}

/* UDP datagram from port 5353 of fe80::2 to @p dst on the ethos link */
static void _mdns_send(otMessage *msg, const uint8_t *dst, uint16_t port)
{
    uint16_t len = otMessageGetLength(msg);
    uint8_t *udp = &_frame[ETH_HDR_LEN + IPV6_HDR_LEN];
    uint8_t dst_mac[6];

    if (UDP_HDR_LEN + len > IPV6_MTU - IPV6_HDR_LEN) {
        DEBUG("openthread_br: mDNS message too long (%u)\n", len);
        return;
    }
    if (dst[0] == 0xff) {
        _multicast_mac(dst_mac, dst);
    }
    else if (_host_mac_known) {
        memcpy(dst_mac, _host_mac, sizeof(dst_mac));
    }
    else {
        return;
    }
    len += UDP_HDR_LEN;
    _ipv6_header(dst_mac, dst, len, PROTO_UDP, 255);
    udp[0] = MDNS_PORT >> 8;
    udp[1] = MDNS_PORT & 0xff;
    udp[2] = port >> 8;
    udp[3] = port & 0xff;
    udp[4] = len >> 8;
    udp[5] = len & 0xff;
    udp[6] = 0;
    udp[7] = 0;
    otMessageRead(msg, 0, &udp[UDP_HDR_LEN], len - UDP_HDR_LEN);
    uint16_t csum = _upper_csum(&_frame[ETH_HDR_LEN], udp, len, PROTO_UDP);

    /* a zero UDP checksum is not allowed over IPv6 */
    if (csum == 0) {
        csum = 0xffff;
    }
    udp[6] = csum >> 8;
    udp[7] = csum & 0xff;
    _send_frame(ETH_HDR_LEN + IPV6_HDR_LEN + len);
}

void otPlatMdnsSendMulticast(otInstance *instance, otMessage *msg, uint32_t if_index)
{
    (void)instance;
    (void)if_index;
    _mdns_send(msg, _mdns_group, MDNS_PORT);
    /* multicast loopback: the node receives its own message too */
    otMessageQueueEnqueue(&_mdns_loopback_multicast, msg);
    event_post(openthread_get_evq(), &_ev_mdns_loopback);
}

void otPlatMdnsSendUnicast(otInstance *instance, otMessage *msg, const otPlatMdnsAddressInfo *addr)
{
    (void)instance;
    if (!memcmp(addr->mAddress.mFields.m8, _ll_addr, sizeof(_ll_addr))) {
        otMessageQueueEnqueue(&_mdns_loopback_unicast, msg);
        event_post(openthread_get_evq(), &_ev_mdns_loopback);
        return;
    }
    _mdns_send(msg, addr->mAddress.mFields.m8, addr->mPort);
    otMessageFree(msg);
}

static void _mdns_loopback_receive(otMessageQueue *queue, bool unicast)
{
    otInstance *ot = openthread_get_instance();
    otPlatMdnsAddressInfo info;
    otMessage *msg;

    memset(&info, 0, sizeof(info));
    memcpy(info.mAddress.mFields.m8, _ll_addr, sizeof(_ll_addr));
    info.mPort = MDNS_PORT;
    info.mInfraIfIndex = INFRA_IF_INDEX;
    while ((msg = otMessageQueueGetHead(queue)) != NULL) {
        otMessageQueueDequeue(queue, msg);
        if (_mdns_listening) {
            otPlatMdnsHandleReceive(ot, msg, unicast, &info);
        }
        else {
            otMessageFree(msg);
        }
    }
}

static void _mdns_loopback_handler(event_t *event)
{
    (void)event;
    _mdns_loopback_receive(&_mdns_loopback_multicast, false);
    _mdns_loopback_receive(&_mdns_loopback_unicast, true);
}

/* SRP server and mDNS of OpenThread on the ethos link */
static void _srp_server_init(otInstance *instance)
{
    otMessageQueueInit(&_mdns_loopback_multicast);
    otMessageQueueInit(&_mdns_loopback_unicast);
    /* the infrastructure interface is running: OpenThread enables mDNS on it
     * and the advertising proxy of the SRP server, the routing manager stays
     * disabled */
    if (otBorderRoutingInit(instance, INFRA_IF_INDEX, true) != OT_ERROR_NONE) {
        puts("openthread_br: cannot initialize the infrastructure interface");
        return;
    }
    otSrpServerSetEnabled(instance, true);
}
#endif

void openthread_border_router_init(otInstance *instance)
{
    ethos_setup(&ethos, &ethos_params[0], 0, _inbuf, sizeof(_inbuf));
    ethos.netdev.event_callback = _ethos_cb;
    if (ethos.netdev.driver->init(&ethos.netdev) < 0) {
        puts("openthread_br: cannot initialize ethos");
        return;
    }

    otIp6SetReceiveFilterEnabled(instance, true);
    otIp6SetReceiveCallback(instance, _ot_receive, NULL);

    _uhcp_timer.callback = _uhcp_timer_cb;
    event_post(openthread_get_evq(), &_ev_uhcp);

#if IS_USED(MODULE_OPENTHREAD_SRP_SERVER)
    _srp_server_init(instance);
#endif
}

/*
 * SPDX-FileCopyrightText: 2026 Inria
 * SPDX-License-Identifier: LGPL-2.1-only
 */

/**
 * @ingroup     tests
 * @{
 *
 * @file
 * @brief       Tests for the nanoMODBUS package
 *
 * A server and a client communicate over the IPv6 loopback address, using
 * the UDP and the TCP transports.
 *
 * @author      Alexandre Abadie <alexandre.abadie@inria.fr>
 *
 * @}
 */

#include <string.h>

#include "embUnit.h"
#include "net/ipv6/addr.h"
#include "thread.h"
#include "ztimer.h"

#include "nanomodbus_riot.h"

#define UDP_PORT            (1502U)
#define TCP_PORT            (1503U)
#define UNUSED_PORT         (1504U)
#define REGS_NUMOF          (16U)
#define COILS_NUMOF         (16U)
#define CLIENT_TIMEOUT_MS   (500)

/* server state, shared by the UDP and TCP servers */
static uint16_t _regs[REGS_NUMOF];
static nmbs_bitfield _coils;

static char _udp_stack[THREAD_STACKSIZE_MAIN];
static char _tcp_stack[THREAD_STACKSIZE_MAIN];

static nmbs_t _client;

static nmbs_error _read_holding_registers(uint16_t address, uint16_t quantity,
                                          uint16_t *registers_out, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if ((address + quantity) > REGS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    memcpy(registers_out, &_regs[address], quantity * sizeof(uint16_t));
    return NMBS_ERROR_NONE;
}

static nmbs_error _write_multiple_registers(uint16_t address, uint16_t quantity,
                                            const uint16_t *registers, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if ((address + quantity) > REGS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    memcpy(&_regs[address], registers, quantity * sizeof(uint16_t));
    return NMBS_ERROR_NONE;
}

/* input register i holds 1000 + i */
static nmbs_error _read_input_registers(uint16_t address, uint16_t quantity,
                                        uint16_t *registers_out, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if ((address + quantity) > REGS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    for (uint16_t i = 0; i < quantity; i++) {
        registers_out[i] = 1000 + address + i;
    }
    return NMBS_ERROR_NONE;
}

static nmbs_error _read_coils(uint16_t address, uint16_t quantity, nmbs_bitfield coils_out,
                              uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if ((address + quantity) > COILS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    for (uint16_t i = 0; i < quantity; i++) {
        nmbs_bitfield_write(coils_out, i, nmbs_bitfield_read(_coils, address + i));
    }
    return NMBS_ERROR_NONE;
}

static nmbs_error _write_single_coil(uint16_t address, bool value, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if (address >= COILS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    nmbs_bitfield_write(_coils, address, value);
    return NMBS_ERROR_NONE;
}

static void _server_create(nmbs_t *server, const nmbs_platform_conf *conf)
{
    nmbs_callbacks callbacks;

    nmbs_callbacks_create(&callbacks);
    callbacks.read_holding_registers = _read_holding_registers;
    callbacks.write_multiple_registers = _write_multiple_registers;
    callbacks.read_input_registers = _read_input_registers;
    callbacks.read_coils = _read_coils;
    callbacks.write_single_coil = _write_single_coil;

    nmbs_server_create(server, 0, conf, &callbacks);
}

static void *_udp_server(void *arg)
{
    (void)arg;

    static sock_udp_t sock;
    static nanomodbus_udp_t udp;
    static nmbs_t server;
    nmbs_platform_conf conf;
    sock_udp_ep_t local = SOCK_IPV6_EP_ANY;

    local.port = UDP_PORT;
    if (sock_udp_create(&sock, &local, NULL, 0) < 0) {
        puts("UDP server: cannot create sock");
        return NULL;
    }
    nanomodbus_udp_init(&udp, &sock, NULL, &conf);
    _server_create(&server, &conf);

    while (1) {
        nmbs_server_poll(&server);
    }

    return NULL;
}

static void *_tcp_server(void *arg)
{
    (void)arg;

    static sock_tcp_queue_t queue;
    static sock_tcp_t socks[1];
    static nmbs_t server;
    sock_tcp_ep_t local = SOCK_IPV6_EP_ANY;

    local.port = TCP_PORT;
    if (sock_tcp_listen(&queue, &local, socks, ARRAY_SIZE(socks), 0) < 0) {
        puts("TCP server: cannot listen");
        return NULL;
    }

    while (1) {
        sock_tcp_t *sock;
        nmbs_platform_conf conf;

        if (sock_tcp_accept(&queue, &sock, SOCK_NO_TIMEOUT) < 0) {
            continue;
        }
        nanomodbus_tcp_init(sock, &conf);
        _server_create(&server, &conf);
        /* serve the connection until it is closed */
        while (nmbs_server_poll(&server) != NMBS_ERROR_TRANSPORT) {}
        sock_tcp_disconnect(sock);
    }

    return NULL;
}

static void _check_requests(nmbs_t *client)
{
    static const uint16_t values[] = { 0x1234, 0xabcd, 0x0000, 0xffff };
    uint16_t regs[ARRAY_SIZE(values)];
    nmbs_bitfield coils;

    memset(regs, 0, sizeof(regs));
    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE,
                          nmbs_write_multiple_registers(client, 2, ARRAY_SIZE(values), values));
    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE,
                          nmbs_read_holding_registers(client, 2, ARRAY_SIZE(values), regs));
    TEST_ASSERT_EQUAL_INT(0, memcmp(values, regs, sizeof(values)));

    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE, nmbs_read_input_registers(client, 5, 2, regs));
    TEST_ASSERT_EQUAL_INT(1005, regs[0]);
    TEST_ASSERT_EQUAL_INT(1006, regs[1]);

    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE, nmbs_write_single_coil(client, 3, true));
    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE, nmbs_write_single_coil(client, 4, false));
    nmbs_bitfield_reset(coils);
    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE, nmbs_read_coils(client, 0, 8, coils));
    TEST_ASSERT(nmbs_bitfield_read(coils, 3));
    TEST_ASSERT(!nmbs_bitfield_read(coils, 4));

    /* the server rejects requests outside of its registers */
    TEST_ASSERT_EQUAL_INT(NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS,
                          nmbs_read_holding_registers(client, REGS_NUMOF - 1, 2, regs));
}

static void test_nanomodbus_udp(void)
{
    sock_udp_t sock;
    nanomodbus_udp_t udp;
    nmbs_platform_conf conf;
    sock_udp_ep_t remote = { .family = AF_INET6, .port = UDP_PORT };

    memcpy(remote.addr.ipv6, &ipv6_addr_loopback, sizeof(remote.addr.ipv6));
    TEST_ASSERT_EQUAL_INT(0, sock_udp_create(&sock, NULL, NULL, 0));
    nanomodbus_udp_init(&udp, &sock, &remote, &conf);
    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE, nmbs_client_create(&_client, &conf));
    nmbs_set_read_timeout(&_client, CLIENT_TIMEOUT_MS);
    nmbs_set_byte_timeout(&_client, CLIENT_TIMEOUT_MS);

    _check_requests(&_client);

    sock_udp_close(&sock);
}

static void test_nanomodbus_udp_timeout(void)
{
    sock_udp_t sock;
    nanomodbus_udp_t udp;
    nmbs_platform_conf conf;
    sock_udp_ep_t remote = { .family = AF_INET6, .port = UNUSED_PORT };
    uint16_t reg;

    memcpy(remote.addr.ipv6, &ipv6_addr_loopback, sizeof(remote.addr.ipv6));
    TEST_ASSERT_EQUAL_INT(0, sock_udp_create(&sock, NULL, NULL, 0));
    nanomodbus_udp_init(&udp, &sock, &remote, &conf);
    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE, nmbs_client_create(&_client, &conf));
    nmbs_set_read_timeout(&_client, CLIENT_TIMEOUT_MS);
    nmbs_set_byte_timeout(&_client, CLIENT_TIMEOUT_MS);

    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_TIMEOUT, nmbs_read_holding_registers(&_client, 0, 1, &reg));

    sock_udp_close(&sock);
}

static void test_nanomodbus_tcp(void)
{
    static sock_tcp_t sock;
    nmbs_platform_conf conf;
    sock_tcp_ep_t remote = { .family = AF_INET6, .port = TCP_PORT };

    memcpy(remote.addr.ipv6, &ipv6_addr_loopback, sizeof(remote.addr.ipv6));
    TEST_ASSERT_EQUAL_INT(0, sock_tcp_connect(&sock, &remote, 0, 0));
    nanomodbus_tcp_init(&sock, &conf);
    TEST_ASSERT_EQUAL_INT(NMBS_ERROR_NONE, nmbs_client_create(&_client, &conf));
    nmbs_set_read_timeout(&_client, CLIENT_TIMEOUT_MS);
    nmbs_set_byte_timeout(&_client, CLIENT_TIMEOUT_MS);

    _check_requests(&_client);

    sock_tcp_disconnect(&sock);
}

Test *tests_nanomodbus(void)
{
    EMB_UNIT_TESTFIXTURES(fixtures) {
        new_TestFixture(test_nanomodbus_udp),
        new_TestFixture(test_nanomodbus_udp_timeout),
        new_TestFixture(test_nanomodbus_tcp),
    };

    EMB_UNIT_TESTCALLER(nanomodbus_tests, NULL, NULL, fixtures);
    return (Test *)&nanomodbus_tests;
}

int main(void)
{
    thread_create(_udp_stack, sizeof(_udp_stack), THREAD_PRIORITY_MAIN - 1, 0,
                  _udp_server, NULL, "udp server");
    thread_create(_tcp_stack, sizeof(_tcp_stack), THREAD_PRIORITY_MAIN - 1, 0,
                  _tcp_server, NULL, "tcp server");

    TESTS_START();
    TESTS_RUN(tests_nanomodbus());
    TESTS_END();

    return 0;
}

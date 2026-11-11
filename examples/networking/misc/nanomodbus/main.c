/*
 * SPDX-FileCopyrightText: 2026 Inria
 * SPDX-License-Identifier: LGPL-2.1-only
 */

/**
 * @file
 * @brief       nanoMODBUS example: Modbus server and client over TCP and UDP
 *
 * The node is a Modbus server on TCP and UDP port 502, the mb shell command
 * is a Modbus client to query the server of another node, or any Modbus TCP
 * server reachable over IPv6.
 *
 * | Table             | Addresses | Content                                |
 * |-------------------|-----------|----------------------------------------|
 * | holding registers | 0 to 15   | read and write, in RAM                 |
 * | input registers   | 0 and 1   | uptime in seconds, high and low words  |
 * | coils             | 0 to 7    | read and write, coil 0 drives LED0     |
 *
 * @author      Alexandre Abadie <alexandre.abadie@inria.fr>
 */

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "msg.h"
#include "mutex.h"
#include "net/ipv6/addr.h"
#include "shell.h"
#include "thread.h"
#include "ztimer.h"

#include "nanomodbus_riot.h"

#define MODBUS_PORT         (502U)
#define HOLDING_REGS_NUMOF  (16U)
#define INPUT_REGS_NUMOF    (2U)
#define COILS_NUMOF         (8U)
#define CLIENT_TIMEOUT_MS   (2000)
#define MAIN_QUEUE_SIZE     (8)

static msg_t _main_msg_queue[MAIN_QUEUE_SIZE];

static char _tcp_stack[THREAD_STACKSIZE_MAIN];
static char _udp_stack[THREAD_STACKSIZE_MAIN];

/* data of the server, shared by the TCP and UDP servers */
static mutex_t _lock = MUTEX_INIT;
static uint16_t _holding_regs[HOLDING_REGS_NUMOF];
static nmbs_bitfield _coils;

static void _write_coil(uint16_t coil, bool value)
{
    mutex_lock(&_lock);
    nmbs_bitfield_write(_coils, coil, value);
    mutex_unlock(&_lock);

#ifdef LED0_ON
    if ((coil == 0) && value) {
        LED0_ON;
    }
    else if (coil == 0) {
        LED0_OFF;
    }
#endif
}

static nmbs_error _read_coils(uint16_t address, uint16_t quantity, nmbs_bitfield coils_out,
                              uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if ((address + quantity) > COILS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    mutex_lock(&_lock);
    for (uint16_t i = 0; i < quantity; i++) {
        nmbs_bitfield_write(coils_out, i, nmbs_bitfield_read(_coils, address + i));
    }
    mutex_unlock(&_lock);
    return NMBS_ERROR_NONE;
}

static nmbs_error _write_single_coil(uint16_t address, bool value, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if (address >= COILS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    _write_coil(address, value);
    return NMBS_ERROR_NONE;
}

static nmbs_error _write_multiple_coils(uint16_t address, uint16_t quantity,
                                        const nmbs_bitfield coils, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if ((address + quantity) > COILS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    for (uint16_t i = 0; i < quantity; i++) {
        _write_coil(address + i, nmbs_bitfield_read(coils, i));
    }
    return NMBS_ERROR_NONE;
}

static nmbs_error _read_holding_registers(uint16_t address, uint16_t quantity,
                                          uint16_t *registers_out, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if ((address + quantity) > HOLDING_REGS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    mutex_lock(&_lock);
    memcpy(registers_out, &_holding_regs[address], quantity * sizeof(uint16_t));
    mutex_unlock(&_lock);
    return NMBS_ERROR_NONE;
}

static nmbs_error _write_single_register(uint16_t address, uint16_t value, uint8_t unit_id,
                                         void *arg)
{
    (void)unit_id;
    (void)arg;

    if (address >= HOLDING_REGS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    mutex_lock(&_lock);
    _holding_regs[address] = value;
    mutex_unlock(&_lock);
    return NMBS_ERROR_NONE;
}

static nmbs_error _write_multiple_registers(uint16_t address, uint16_t quantity,
                                            const uint16_t *registers, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    if ((address + quantity) > HOLDING_REGS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    mutex_lock(&_lock);
    memcpy(&_holding_regs[address], registers, quantity * sizeof(uint16_t));
    mutex_unlock(&_lock);
    return NMBS_ERROR_NONE;
}

/* input registers 0 and 1: uptime in seconds, high and low words */
static nmbs_error _read_input_registers(uint16_t address, uint16_t quantity,
                                        uint16_t *registers_out, uint8_t unit_id, void *arg)
{
    (void)unit_id;
    (void)arg;

    uint32_t uptime = ztimer_now(ZTIMER_MSEC) / MS_PER_SEC;
    uint16_t regs[INPUT_REGS_NUMOF] = { uptime >> 16, uptime & 0xffff };

    if ((address + quantity) > INPUT_REGS_NUMOF) {
        return NMBS_EXCEPTION_ILLEGAL_DATA_ADDRESS;
    }
    memcpy(registers_out, &regs[address], quantity * sizeof(uint16_t));
    return NMBS_ERROR_NONE;
}

static void _server_create(nmbs_t *server, const nmbs_platform_conf *conf)
{
    nmbs_callbacks callbacks;

    nmbs_callbacks_create(&callbacks);
    callbacks.read_coils = _read_coils;
    callbacks.write_single_coil = _write_single_coil;
    callbacks.write_multiple_coils = _write_multiple_coils;
    callbacks.read_holding_registers = _read_holding_registers;
    callbacks.write_single_register = _write_single_register;
    callbacks.write_multiple_registers = _write_multiple_registers;
    callbacks.read_input_registers = _read_input_registers;

    /* the unit identifier is not checked over TCP and UDP */
    nmbs_server_create(server, 0, conf, &callbacks);
}

static void *_tcp_server(void *arg)
{
    (void)arg;

    static sock_tcp_queue_t queue;
    static sock_tcp_t socks[1];
    static nmbs_t server;
    sock_tcp_ep_t local = SOCK_IPV6_EP_ANY;

    local.port = MODBUS_PORT;
    if (sock_tcp_listen(&queue, &local, socks, ARRAY_SIZE(socks), 0) < 0) {
        puts("modbus: cannot listen on TCP");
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
        /* one connection at a time, served until the client closes it */
        while (nmbs_server_poll(&server) != NMBS_ERROR_TRANSPORT) {}
        sock_tcp_disconnect(sock);
    }

    return NULL;
}

static void *_udp_server(void *arg)
{
    (void)arg;

    static sock_udp_t sock;
    static nanomodbus_udp_t udp;
    static nmbs_t server;
    nmbs_platform_conf conf;
    sock_udp_ep_t local = SOCK_IPV6_EP_ANY;

    local.port = MODBUS_PORT;
    if (sock_udp_create(&sock, &local, NULL, 0) < 0) {
        puts("modbus: cannot create the UDP sock");
        return NULL;
    }
    /* without a remote endpoint, the server replies to the sender of each request */
    nanomodbus_udp_init(&udp, &sock, NULL, &conf);
    _server_create(&server, &conf);

    while (1) {
        nmbs_server_poll(&server);
    }

    return NULL;
}

static int _usage(void)
{
    puts("usage: mb <tcp|udp> <address> read <register> [<count>]   read holding registers\n"
         "       mb <tcp|udp> <address> write <register> <value>    write a holding register\n"
         "       mb <tcp|udp> <address> input <register> [<count>]  read input registers\n"
         "       mb <tcp|udp> <address> coil <coil> [0|1]           read or write a coil\n"
         "<address>: IPv6 address of the server, fe80::1%6 for a link local address of\n"
         "interface 6");
    return 1;
}

/* IPv6 address, with the interface after % */
static int _parse_address(sock_udp_ep_t *ep, char *str)
{
    char *iface = strchr(str, '%');

    memset(ep, 0, sizeof(*ep));
    ep->family = AF_INET6;
    ep->port = MODBUS_PORT;
    if (iface != NULL) {
        *iface = '\0';
        ep->netif = atoi(iface + 1);
    }
    if (ipv6_addr_from_str((ipv6_addr_t *)ep->addr.ipv6, str) == NULL) {
        return -EINVAL;
    }
    return 0;
}

static int _read_registers(nmbs_t *client, bool input, uint16_t address, int argc, char **argv)
{
    uint16_t regs[HOLDING_REGS_NUMOF];
    unsigned count = (argc == 6) ? strtoul(argv[5], NULL, 0) : 1;
    nmbs_error err;

    if ((count == 0) || (count > ARRAY_SIZE(regs))) {
        printf("mb: 1 to %u registers\n", (unsigned)ARRAY_SIZE(regs));
        return 1;
    }
    if (input) {
        err = nmbs_read_input_registers(client, address, count, regs);
    }
    else {
        err = nmbs_read_holding_registers(client, address, count, regs);
    }
    if (err != NMBS_ERROR_NONE) {
        printf("mb: %s\n", nmbs_strerror(err));
        return 1;
    }
    for (unsigned i = 0; i < count; i++) {
        printf("%s register %u: %u\n", input ? "input" : "holding", address + i, regs[i]);
    }
    return 0;
}

static int _coil(nmbs_t *client, uint16_t address, int argc, char **argv)
{
    static nmbs_bitfield coils;
    nmbs_error err;

    if (argc == 6) {
        err = nmbs_write_single_coil(client, address, strtoul(argv[5], NULL, 0) != 0);
    }
    else {
        nmbs_bitfield_reset(coils);
        err = nmbs_read_coils(client, address, 1, coils);
        if (err == NMBS_ERROR_NONE) {
            printf("coil %u: %u\n", address, nmbs_bitfield_read(coils, 0) ? 1 : 0);
        }
    }
    if (err != NMBS_ERROR_NONE) {
        printf("mb: %s\n", nmbs_strerror(err));
        return 1;
    }
    return 0;
}

static int _request(nmbs_t *client, int argc, char **argv)
{
    uint16_t address = strtoul(argv[4], NULL, 0);

    nmbs_set_read_timeout(client, CLIENT_TIMEOUT_MS);
    nmbs_set_byte_timeout(client, CLIENT_TIMEOUT_MS);

    if (!strcmp(argv[3], "read")) {
        return _read_registers(client, false, address, argc, argv);
    }
    if (!strcmp(argv[3], "input")) {
        return _read_registers(client, true, address, argc, argv);
    }
    if (!strcmp(argv[3], "coil")) {
        return _coil(client, address, argc, argv);
    }
    if (!strcmp(argv[3], "write") && (argc == 6)) {
        nmbs_error err = nmbs_write_single_register(client, address, strtoul(argv[5], NULL, 0));

        if (err != NMBS_ERROR_NONE) {
            printf("mb: %s\n", nmbs_strerror(err));
            return 1;
        }
        return 0;
    }
    return _usage();
}

static int _mb_tcp(const sock_tcp_ep_t *remote, int argc, char **argv)
{
    static sock_tcp_t sock;
    static nmbs_t client;
    nmbs_platform_conf conf;
    int res = sock_tcp_connect(&sock, remote, 0, 0);

    if (res < 0) {
        printf("mb: cannot connect: %s\n", strerror(-res));
        return 1;
    }
    nanomodbus_tcp_init(&sock, &conf);
    nmbs_client_create(&client, &conf);
    res = _request(&client, argc, argv);
    sock_tcp_disconnect(&sock);
    return res;
}

static int _mb_udp(const sock_udp_ep_t *remote, int argc, char **argv)
{
    static sock_udp_t sock;
    static nanomodbus_udp_t udp;
    static nmbs_t client;
    nmbs_platform_conf conf;
    int res;

    if (sock_udp_create(&sock, NULL, NULL, 0) < 0) {
        puts("mb: cannot create the UDP sock");
        return 1;
    }
    nanomodbus_udp_init(&udp, &sock, remote, &conf);
    nmbs_client_create(&client, &conf);
    res = _request(&client, argc, argv);
    sock_udp_close(&sock);
    return res;
}

static int _mb_cmd(int argc, char **argv)
{
    sock_udp_ep_t remote;

    if ((argc < 5) || (argc > 6)) {
        return _usage();
    }
    if (_parse_address(&remote, argv[2]) < 0) {
        printf("mb: invalid address %s\n", argv[2]);
        return 1;
    }
    if (!strcmp(argv[1], "tcp")) {
        /* TCP and UDP endpoints are the same structure */
        return _mb_tcp(&remote, argc, argv);
    }
    if (!strcmp(argv[1], "udp")) {
        return _mb_udp(&remote, argc, argv);
    }
    return _usage();
}

SHELL_COMMAND(mb, "Modbus client over TCP or UDP", _mb_cmd);

int main(void)
{
    /* the shell commands of GNRC (e.g. ping) receive messages in this thread */
    msg_init_queue(_main_msg_queue, MAIN_QUEUE_SIZE);

    thread_create(_tcp_stack, sizeof(_tcp_stack), THREAD_PRIORITY_MAIN - 1, 0,
                  _tcp_server, NULL, "modbus tcp");
    thread_create(_udp_stack, sizeof(_udp_stack), THREAD_PRIORITY_MAIN - 1, 0,
                  _udp_server, NULL, "modbus udp");
    printf("modbus: server on TCP and UDP port %u\n", MODBUS_PORT);

    char line_buf[SHELL_DEFAULT_BUFSIZE];
    shell_run(NULL, line_buf, SHELL_DEFAULT_BUFSIZE);

    return 0;
}

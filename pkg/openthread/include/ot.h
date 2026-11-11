/*
 * SPDX-FileCopyrightText: 2017 Inria
 * SPDX-License-Identifier: LGPL-2.1-only
 */

#pragma once

/**
 * @defgroup    pkg_openthread_cli   OpenThread
 * @ingroup     pkg_openthread
 * @brief       An open source implementation of Thread stack
 * @see         https://github.com/openthread/openthread
 *
 * Thread is a mesh oriented network stack running for IEEE802.15.4 networks.
 *
 * OpenThread runs in its own thread, on an event queue: the OpenThread API
 * must only be called from that thread. Post an event to the queue returned by
 * @ref openthread_get_evq to call it from the application:
 *
 * ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ {.c}
 * #include "ot.h"
 * #include "openthread/thread.h"
 * static void _panid_handler(event_t *event);
 * static event_t event_panid = {
 *     .handler = _panid_handler
 * };
 * static void _panid_handler(event_t *event)
 * {
 *     (void) event;
 *     uint16_t panid = otLinkGetPanId(openthread_get_instance());
 *     do_something_with_panid(panid);
 * }
 * int main(void)
 * {
 *     event_post(openthread_get_evq(), &event_panid);
 *     return 0;
 * }
 * ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
 *
 * The radio is driven through the IEEE 802.15.4 Radio HAL: every radio of
 * RIOT with a Radio HAL implementation can be used.
 *
 * With `openthread_border_router` (and `openthread_ftd`), the node is the
 * border router of the Thread network over ethos, with the host tools of
 * `gnrc_border_router` (`ethos_uhcpd.py`, `start_network.sh`): the prefix
 * of the host is published as an on-mesh prefix with a default route.
 *
 * With `openthread_srp_server`, the border router is also the SRP server of
 * the Thread network and advertises the registered services with mDNS on the
 * ethos link (see contrib/border_router.c).
 *
 * With `openthread_coaps`, the CoAP secure API of OpenThread is built (CoAP
 * over DTLS, `otCoapSecure*`, with a PSK or X.509 certificates), and the
 * `coaps` commands of the CLI.
 *
 * With `openthread_rcp`, the node is the Radio Co-Processor of an OpenThread
 * host (e.g. the border router `otbr-agent`): spinel over HDLC on
 * @ref OPENTHREAD_RCP_UART_DEV. stdio must not use this UART (`stdio_null`).
 *
 * The configuration values of OpenThread (`OPENTHREAD_CONFIG_*`, see the
 * `src/core/config/` headers of OpenThread) are set by the application with
 * its CFLAGS, e.g. `CFLAGS += -DOPENTHREAD_CONFIG_MLE_MAX_CHILDREN=5`:
 * OpenThread is built with the macros of the application (`riotbuild.h`),
 * they take precedence over the defaults of the package
 * (`include/platform_config.h`) and of OpenThread.
 *
 * The alarms of OpenThread run on `ZTIMER_MSEC` and `ZTIMER_USEC`. The
 * microsecond alarm is only set while OpenThread times something itself: the
 * CSMA-CA backoffs on radios without CSMA-CA in hardware, the delay before a
 * retransmission, an energy scan. With `ztimer_ondemand_timer`, the timer
 * behind `ZTIMER_USEC` is stopped the rest of the time, e.g. on a sleepy end
 * device.
 *
 * When `OPENTHREAD_PANID` and `OPENTHREAD_CHANNEL` are defined, OpenThread
 * starts at boot with an active dataset built from them (and the defaults of
 * the other `OPENTHREAD_*` dataset macros): the nodes built with the same
 * values form one network.
 *
 * @{
 * @file
 * @author      Jose Ignacio Alamos <jialamos@uc.cl>
 * @author      Baptiste Clenet <bapclenet@gmail.com>
 */

#include <stdbool.h>

#include "event.h"
#include "net/ieee802154/radio.h"
#include "openthread/instance.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @name    OpenThread configuration
 * @{
 */
#ifndef OPENTHREAD_STACKSIZE
/**
 * @brief   Stack size of the OpenThread thread
 */
#define OPENTHREAD_STACKSIZE        (THREAD_STACKSIZE_MAIN * 2)
#endif

#ifndef OPENTHREAD_PRIORITY
/**
 * @brief   Priority of the OpenThread thread
 */
#define OPENTHREAD_PRIORITY         (THREAD_PRIORITY_MAIN - 5)
#endif

#ifndef OPENTHREAD_RX_SENSITIVITY
/**
 * @brief   Receive sensitivity of the radio in dBm, reported to OpenThread
 *          (the Radio HAL doesn't provide it)
 */
#define OPENTHREAD_RX_SENSITIVITY   (-100)
#endif

#ifndef OPENTHREAD_SRC_MATCH_ENTRIES
/**
 * @brief   Entries of the source address match table, for the short and for
 *          the extended addresses: the children with pending frames, at most
 *          `OPENTHREAD_CONFIG_MLE_MAX_CHILDREN` (10 by default)
 */
#define OPENTHREAD_SRC_MATCH_ENTRIES    (10U)
#endif

#ifndef OPENTHREAD_RCP_UART_DEV
/**
 * @brief   UART of the spinel link of the Radio Co-Processor
 *          (`openthread_rcp`), not usable by stdio
 */
#define OPENTHREAD_RCP_UART_DEV     UART_DEV(0)
#endif

#ifndef OPENTHREAD_RCP_UART_BAUDRATE
/**
 * @brief   Baudrate of the spinel link of the Radio Co-Processor
 */
#define OPENTHREAD_RCP_UART_BAUDRATE    (115200U)
#endif

#ifndef OPENTHREAD_RCP_RX_BUFSIZE
/**
 * @brief   Size of the buffer of the bytes received on the spinel link
 */
#define OPENTHREAD_RCP_RX_BUFSIZE   (512U)
#endif

#ifndef OPENTHREAD_NETWORK_NAME
/**
 * @brief   Network name of the dataset started at boot
 */
#define OPENTHREAD_NETWORK_NAME     "RIOT"
#endif

#ifndef OPENTHREAD_EXT_PANID
/**
 * @brief   Extended PAN ID of the dataset started at boot (8 bytes)
 */
#define OPENTHREAD_EXT_PANID        { 0xde, 0xad, 0x00, 0xbe, 0xef, 0x00, 0xca, 0xfe }
#endif

#ifndef OPENTHREAD_NETWORK_KEY
/**
 * @brief   Network key of the dataset started at boot (16 bytes)
 */
#define OPENTHREAD_NETWORK_KEY      { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, \
                                      0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff }
#endif

#ifndef OPENTHREAD_MESH_LOCAL_PREFIX
/**
 * @brief   Mesh local prefix of the dataset started at boot (8 bytes)
 */
#define OPENTHREAD_MESH_LOCAL_PREFIX { 0xfd, 0xde, 0xad, 0x00, 0xbe, 0xef, 0x00, 0x00 }
#endif
/** @} */

/**
 * @brief   Get the OpenThread event queue
 *
 * @return  pointer to the event queue
 */
event_queue_t *openthread_get_evq(void);

/**
 * @brief   Get the OpenThread instance
 *
 * @return  pointer to the OpenThread instance
 */
otInstance *openthread_get_instance(void);

/**
 * @brief   Lock OpenThread to call its API from another thread than the
 *          OpenThread thread
 *
 * The OpenThread thread holds the lock while it handles an event (tasklets,
 * alarms, radio). The lock is recursive.
 */
void openthread_lock(void);

/**
 * @brief   Try to lock OpenThread
 *
 * @retval  true    the lock is held by the calling thread
 * @retval  false   another thread holds the lock
 */
bool openthread_trylock(void);

/**
 * @brief   Unlock OpenThread, locked with @ref openthread_lock or
 *          @ref openthread_trylock
 */
void openthread_unlock(void);

/**
 * @brief   Bootstrap OpenThread: initialize the radio and start the
 *          OpenThread thread (called by auto_init)
 */
void openthread_bootstrap(void);

/**
 * @brief   Initialize the OpenThread radio layer
 *
 * @internal Called from the OpenThread thread, before the OpenThread
 *           instance is initialized.
 *
 * @param[in]  dev  Radio HAL device of the radio
 *
 * @retval  0 on success
 * @retval  negative errno on error
 */
int openthread_radio_init(ieee802154_dev_t *dev);

/**
 * @brief   Initialize the alarms: the millisecond clock runs while OpenThread
 *          runs, also with ztimer_ondemand
 *
 * @internal Called from the OpenThread thread, before the OpenThread
 *           instance is initialized.
 */
void openthread_alarm_init(void);

/**
 * @brief   Initialize the spinel link of the Radio Co-Processor
 *
 * @internal Called from the OpenThread thread, with `openthread_rcp`.
 *
 * @param[in]  instance  OpenThread instance
 */
void openthread_rcp_init(otInstance *instance);

/**
 * @brief   Initialize the border router over ethos
 *
 * @internal Called from the OpenThread thread, with
 *           `openthread_border_router`.
 *
 * @param[in]  instance  OpenThread instance
 */
void openthread_border_router_init(otInstance *instance);

/**
 * @brief   Initialize the OpenThread CLI on the RIOT shell (`ot` command)
 *
 * @internal Called from the OpenThread thread.
 *
 * @param[in]  instance  OpenThread instance
 */
void ot_shell_init(otInstance *instance);

#ifdef __cplusplus
}
#endif

/** @} */

// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS: hands the service's pictures (Metal textures) to an app, and starts the service when an app needs it.
 *
 * Everything else goes over the Unix socket, as on Linux. A Metal texture can't: Apple lets it cross to another process
 * only over XPC, and XPC only works for a service that launchd starts (macos/service.sh registers ours). So the service
 * keeps the textures under a random number, sends that number over the socket, and the app asks for them with it.
 *
 * Only the service makes textures and only apps ask for them, which is all that our Vulkan and Metal clients do.
 *
 * @ingroup ipc_shared
 */

#pragma once

#include "xrt/xrt_results.h"

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sockaddr_un;

//! The name launchd knows the service by; also in macos/service.sh.
#define IPC_MACOS_SERVICE_NAME "org.psvr2-driverkit.monado-service"

/*!
 * Service: start answering apps. Call when the socket listens, it is also what tells a waiting app that the service is up.
 *
 * @return false if launchd didn't start this process: apps can then connect but not get any picture.
 */
bool
ipc_macos_textures_serve(void);

/*!
 * Service: keep @p count shareable id<MTLTexture> for the process @p pid to fetch once. Takes its own references.
 */
xrt_result_t
ipc_macos_textures_offer(void *const *textures, uint32_t count, pid_t pid, uint64_t *out_token);

/*!
 * App: get the textures. Every one returned holds a reference that the caller owns.
 */
xrt_result_t
ipc_macos_textures_fetch(uint64_t token, uint32_t count, void **out_textures);

/*!
 * App: nobody listens on the socket. Have launchd start the service, wait until it is ready and connect again.
 *
 * @param[in,out] inout_socket Closed and replaced by a new one.
 * @return As connect(), errno included.
 */
int
ipc_macos_wake_and_connect(int *inout_socket, const struct sockaddr_un *addr);

//! Both: what SOCK_CLOEXEC and MSG_NOSIGNAL do on Linux, for a connected socket.
void
ipc_macos_socket_setup(int socket);

#ifdef __cplusplus
}
#endif

/* Koriki offline achievements (Miyoo Mini).
 *
 * The OfflineCheevos app keeps the user's own copy of the achievement data on
 * the SD card. While the file "on" exists there, every request of rc_client is
 * answered from that copy and the unlocks are appended to pending.txt, which
 * the app sends later. Nothing goes to the network and only softcore is used. */
#ifndef __RARCH_CHEEVOS_OFFLINE_H
#define __RARCH_CHEEVOS_OFFLINE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "../deps/rcheevos/include/rc_client.h"

RETRO_BEGIN_DECLS

#ifndef RCHEEVOS_OFFLINE_DIR
#define RCHEEVOS_OFFLINE_DIR "/mnt/SDCARD/App/offline_cheevos/db"
#endif

/* Reads the switch from the SD card; called once per content load. */
void rcheevos_offline_refresh(void);

/* True while the loaded content uses the offline copy. */
bool rcheevos_offline_active(void);

/* Same contract as rcheevos_client_server_call. The callback runs before
 * this returns. */
void rcheevos_offline_server_call(const rc_api_request_t* request,
   rc_client_server_callback_t callback, void* callback_data, rc_client_t* client);

RETRO_END_DECLS

#endif

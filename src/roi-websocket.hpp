#pragma once

/* obs-websocket 5.x vendor API integration ("obs-roi-ui" vendor).
 * Degrades to a no-op when obs-websocket is not available. */

#ifdef __cplusplus
extern "C" {
#endif

/* Must be called from obs_module_post_load (obs-websocket requirement) */
void InitRoiWebsocket(void);

#ifdef __cplusplus
}

/* Emits the "region_enabled_changed" vendor event (no-op without vendor) */
void EmitRegionEnabledChanged(const char *id, bool enabled);
#endif

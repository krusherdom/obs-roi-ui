/*
Plugin Name
Copyright (C) <Year> <Developer> <Email Address>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include <obs-module.h>
#include <plugin-support.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

void InitRoiEditor(void);
void FreeRoiEditor(void);
void InitEncoderPreview(void);
void InitRoiWebsocket(void);

bool obs_module_load(void)
{
	InitRoiEditor();
	InitEncoderPreview();
	obs_log(LOG_INFO, "plugin loaded successfully (version %s)",
		PLUGIN_VERSION);
	return true;
}

/* obs-websocket requires vendor registration to happen in post_load */
void obs_module_post_load(void)
{
	InitRoiWebsocket();
}

void obs_module_unload(void)
{
	FreeRoiEditor();
	obs_log(LOG_INFO, "plugin unloaded");
}

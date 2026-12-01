#include "roi-websocket.hpp"
#include "roi-editor.hpp"

#ifdef BUILD_STANDALONE
#include "external/obs-websocket-api.h"
#else
#include "obs-websocket-api.h"
#endif

#include <plugin-support.h>

#include <QMetaObject>
#include <QThread>

#include <functional>

static obs_websocket_vendor vendor = nullptr;

/* Vendor requests arrive on obs-websocket's thread; the region model lives
 * on the Qt main thread. Blocking marshal is safe here: obs-websocket never
 * runs on the Qt thread and the Qt thread never waits on obs-websocket. */
static void RunOnUiThread(std::function<void()> fn)
{
	if (QThread::currentThread() == roi_edit->thread()) {
		fn();
		return;
	}

	QMetaObject::invokeMethod(roi_edit, std::move(fn),
				  Qt::BlockingQueuedConnection);
}

/* Resolve a region from request data by "id" (preferred) or unique "name" */
static QString ResolveRegionId(obs_data_t *request_data)
{
	const char *id = obs_data_get_string(request_data, "id");
	if (id && *id)
		return QString::fromUtf8(id);

	const char *name = obs_data_get_string(request_data, "name");
	if (name && *name)
		return roi_edit->FindRegionIdByName(QString::fromUtf8(name));

	return QString();
}

static void GetRegionsRequest(obs_data_t *request_data,
			      obs_data_t *response_data, void *)
{
	RunOnUiThread([&]() {
		const char *scene_uuid =
			obs_data_get_string(request_data, "scene_uuid");
		OBSDataArrayAutoRelease regions = roi_edit->EnumRegionsData(
			scene_uuid && *scene_uuid ? scene_uuid : nullptr);
		obs_data_set_array(response_data, "regions", regions);
		obs_data_set_bool(response_data, "success", true);
	});
}

static void SetRegionEnabledRequest(obs_data_t *request_data,
				    obs_data_t *response_data, void *)
{
	RunOnUiThread([&]() {
		QString id = ResolveRegionId(request_data);
		if (id.isEmpty() || !roi_edit->FindRegionById(id)) {
			obs_data_set_bool(response_data, "success", false);
			obs_data_set_string(response_data, "error",
					    "region not found");
			return;
		}

		const bool enabled =
			obs_data_get_bool(request_data, "enabled");
		roi_edit->SetRegionEnabled(id, enabled);
		obs_data_set_bool(response_data, "success", true);
		obs_data_set_bool(response_data, "enabled", enabled);
	});
}

static void ToggleRegionRequest(obs_data_t *request_data,
				obs_data_t *response_data, void *)
{
	RunOnUiThread([&]() {
		QString id = ResolveRegionId(request_data);
		obs_data_t *region = id.isEmpty()
					     ? nullptr
					     : roi_edit->FindRegionById(id);
		if (!region) {
			obs_data_set_bool(response_data, "success", false);
			obs_data_set_string(response_data, "error",
					    "region not found");
			return;
		}

		const bool enabled = !obs_data_get_bool(region, "enabled");
		roi_edit->SetRegionEnabled(id, enabled);
		obs_data_set_bool(response_data, "success", true);
		obs_data_set_bool(response_data, "enabled", enabled);
	});
}

static void GetStatusRequest(obs_data_t *, obs_data_t *response_data, void *)
{
	RunOnUiThread([&]() {
		obs_data_set_bool(response_data, "roi_enabled",
				  roi_edit->RoiGloballyEnabled());
		obs_data_set_int(response_data, "region_count",
				 (long long)roi_edit->TotalRegionCount());
		obs_data_set_bool(response_data, "success", true);
	});
}

#ifdef ROI_DEBUG
/* Debug builds only: exercise the encoder-error watchdog (halt + notice)
 * without hardware that actually fails */
static void SimulateEncoderErrorRequest(obs_data_t *request_data,
					obs_data_t *response_data, void *)
{
	const char *name = obs_data_get_string(request_data, "output");
	RoiHandleEncoderError(name && *name ? name : "simulated");
	obs_data_set_bool(response_data, "success", true);
}
#endif

void EmitRegionEnabledChanged(const char *id, bool enabled)
{
	if (!vendor)
		return;

	OBSDataAutoRelease data = obs_data_create();
	obs_data_set_string(data, "id", id);
	obs_data_set_bool(data, "enabled", enabled);
	obs_websocket_vendor_emit_event(vendor, "region_enabled_changed",
					data);
}

extern "C" void InitRoiWebsocket(void)
{
	vendor = obs_websocket_register_vendor("obs-roi-ui");
	if (!vendor) {
		obs_log(LOG_INFO,
			"obs-websocket not available, vendor API disabled");
		return;
	}

	obs_websocket_vendor_register_request(vendor, "get_regions",
					      GetRegionsRequest, nullptr);
	obs_websocket_vendor_register_request(vendor, "set_region_enabled",
					      SetRegionEnabledRequest,
					      nullptr);
	obs_websocket_vendor_register_request(vendor, "toggle_region",
					      ToggleRegionRequest, nullptr);
	obs_websocket_vendor_register_request(vendor, "get_status",
					      GetStatusRequest, nullptr);
#ifdef ROI_DEBUG
	obs_websocket_vendor_register_request(vendor,
					      "simulate_encoder_error",
					      SimulateEncoderErrorRequest,
					      nullptr);
#endif

	obs_log(LOG_INFO, "obs-websocket vendor API registered");
}

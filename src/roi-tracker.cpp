#include "roi-tracker.hpp"

#include <obs-module.h>
#include <util/platform.h>
#include <graphics/matrix4.h>

#include <algorithm>
#include <cmath>
#include <cstring>

static constexpr uint32_t kBlockAlign = 16; /* H.264 as baseline */
static constexpr int32_t kMinBlockSize = 16;

static RoiTracker tracker_instance;

RoiTracker *GetRoiTracker()
{
	return &tracker_instance;
}

/*
 * Shared geometry helpers
 */

struct FindItemCtx {
	int64_t id;
	obs_sceneitem_t *found = nullptr;
	obs_sceneitem_t *group = nullptr;
	obs_sceneitem_t *current_group = nullptr;
};

static bool FindItemCb(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto ctx = static_cast<FindItemCtx *>(param);

	if (obs_sceneitem_get_id(item) == ctx->id) {
		ctx->found = item;
		ctx->group = ctx->current_group;
		return false;
	}

	if (obs_sceneitem_is_group(item)) {
		ctx->current_group = item;
		obs_sceneitem_group_enum_items(item, FindItemCb, ctx);
		ctx->current_group = nullptr;
		if (ctx->found)
			return false;
	}

	return true;
}

obs_sceneitem_t *RoiFindSceneItemRecursive(obs_scene_t *scene, int64_t id,
					   obs_sceneitem_t **parent_group)
{
	if (parent_group)
		*parent_group = nullptr;
	if (!scene)
		return nullptr;

	FindItemCtx ctx;
	ctx.id = id;
	obs_scene_enum_items(scene, FindItemCb, &ctx);

	if (parent_group)
		*parent_group = ctx.group;
	return ctx.found;
}

static void ItemAABB(obs_sceneitem_t *item, const matrix4 *parent_transform,
		     float priority, obs_encoder_roi &out)
{
	matrix4 boxTransform;
	obs_sceneitem_get_box_transform(item, &boxTransform);

	vec3 tl, br;
	vec3_set(&tl, M_INFINITE, M_INFINITE, 0.0f);
	vec3_set(&br, -M_INFINITE, -M_INFINITE, 0.0f);

	auto GetMinPos = [&](float x, float y) {
		vec3 pos;
		vec3_set(&pos, x, y, 0.0f);
		vec3_transform(&pos, &pos, &boxTransform);
		if (parent_transform)
			vec3_transform(&pos, &pos, parent_transform);
		vec3_min(&tl, &tl, &pos);
		vec3_max(&br, &br, &pos);
	};

	GetMinPos(0.0f, 0.0f);
	GetMinPos(1.0f, 0.0f);
	GetMinPos(0.0f, 1.0f);
	GetMinPos(1.0f, 1.0f);

	out.left = (uint32_t)std::max(tl.x, 0.0f);
	out.top = (uint32_t)std::max(tl.y, 0.0f);
	out.right = (uint32_t)std::max(br.x, 0.0f);
	out.bottom = (uint32_t)std::max(br.y, 0.0f);
	out.priority = priority;
}

static bool ResolveItemAABB(obs_scene_t *scene, int64_t item_id,
			    float priority, obs_encoder_roi &out)
{
	obs_sceneitem_t *group = nullptr;
	obs_sceneitem_t *item =
		RoiFindSceneItemRecursive(scene, item_id, &group);

	if (!item || !obs_sceneitem_visible(item))
		return false;
	if (group && !obs_sceneitem_visible(group))
		return false;

	if (group) {
		matrix4 groupTransform;
		obs_sceneitem_get_draw_transform(group, &groupTransform);
		ItemAABB(item, &groupTransform, priority, out);
	} else {
		ItemAABB(item, nullptr, priority, out);
	}

	return true;
}

bool RoiResolveTrackedRect(obs_scene_t *scene, int64_t item_id, float priority,
			   obs_encoder_roi &out)
{
	if (!ResolveItemAABB(scene, item_id, priority, out))
		return false;

	return out.right > out.left && out.bottom > out.top;
}

bool RoiResolvePinnedRect(obs_scene_t *scene, int64_t item_id, int32_t off_x,
			  int32_t off_y, uint32_t width, uint32_t height,
			  float priority, obs_encoder_roi &out)
{
	obs_encoder_roi aabb;
	if (!ResolveItemAABB(scene, item_id, priority, aabb))
		return false;

	const int64_t left = (int64_t)aabb.left + off_x;
	const int64_t top = (int64_t)aabb.top + off_y;

	out.left = (uint32_t)std::clamp<int64_t>(left, 0, 16384);
	out.top = (uint32_t)std::clamp<int64_t>(top, 0, 16384);
	out.right = (uint32_t)std::clamp<int64_t>(left + width, 0, 16384);
	out.bottom = (uint32_t)std::clamp<int64_t>(top + height, 0, 16384);
	out.priority = priority;

	return out.right > out.left && out.bottom > out.top;
}

/// Split specified ROI up into multiple based on given mode
void RoiSmoothExpand(std::vector<obs_encoder_roi> &regions,
		     const obs_encoder_roi &roi, int smoothing_type, int steps,
		     double edge_priority)
{
	int max_steps = 0;
	uint32_t width = roi.right - roi.left;
	uint32_t height = roi.bottom - roi.top;

	// Figure out how many steps we can even do
	if (smoothing_type == kRoiSmoothingInside) {
		max_steps = std::min(width / kMinBlockSize / 2,
				     height / kMinBlockSize / 2);
	} else if (smoothing_type == kRoiSmoothingOutside) {
		max_steps = 64; // limit to something reasonable
	} else if (smoothing_type == kRoiSmoothingEdge) {
		// Effectively gives us inside + outside
		max_steps = std::min(width / kMinBlockSize + 1,
				     height / kMinBlockSize + 1);
	}

	steps = std::min(steps, max_steps);

	if (smoothing_type == kRoiSmoothingNone || steps < 2) {
		regions.push_back(roi);
		return;
	}

	// Just create a bunch of additional zones fading to outside priority
	double interval = (roi.priority - edge_priority) / (double)(steps - 1);

	int32_t step_offset = 0;
	if (smoothing_type == kRoiSmoothingEdge)
		step_offset = -steps / 2 + 1;
	else if (smoothing_type == kRoiSmoothingInside)
		step_offset = -steps + 1;

	for (int32_t step = 0; step < steps; step++) {
		float region_priority = std::clamp(
			roi.priority - (float)(interval * step), -1.0f, 1.0f);

		int32_t mul = step + step_offset;
		uint32_t top = std::clamp(
			(int32_t)roi.top - kMinBlockSize * mul, 0, 16384);
		uint32_t bottom = std::clamp(
			(int32_t)roi.bottom + kMinBlockSize * mul, 0, 16384);
		uint32_t left = std::clamp(
			(int32_t)roi.left - kMinBlockSize * mul, 0, 16384);
		uint32_t right = std::clamp(
			(int32_t)roi.right + kMinBlockSize * mul, 0, 16384);

		obs_encoder_roi step_region = {
			top, bottom, left, right, region_priority,
		};
		regions.push_back(step_region);
	}
}

/*
 * Tracker
 */

static bool RoiEqual(const obs_encoder_roi &a, const obs_encoder_roi &b)
{
	return a.top == b.top && a.bottom == b.bottom && a.left == b.left &&
	       a.right == b.right && a.priority == b.priority;
}

static bool RectsEqual(const std::vector<obs_encoder_roi> &a,
		       const std::vector<obs_encoder_roi> &b)
{
	return a.size() == b.size() &&
	       std::equal(a.begin(), a.end(), b.begin(), RoiEqual);
}

bool RoiIsAmfEncoder(obs_encoder_t *encoder)
{
	const char *id = encoder ? obs_encoder_get_id(encoder) : nullptr;
	/* h264_texture_amf, h265_texture_amf, av1_texture_amf and the
	 * *_fallback_amf variants */
	return id && strstr(id, "_amf") != nullptr;
}

static const char *SafeStr(const char *s)
{
	return s ? s : "";
}

void RoiTracker::Publish(std::shared_ptr<const RoiSnapshot> snap)
{
	std::lock_guard<std::mutex> lock(snapshot_mutex);
	snapshot = std::move(snap);
}

std::vector<obs_encoder_roi>
RoiTracker::BuildCanvasRects(const RoiSnapshot &snap)
{
	std::vector<obs_encoder_roi> canvas;

	if (!snap.enabled)
		return canvas;

	OBSSourceAutoRelease scene_source;
	obs_scene_t *scene = nullptr;
	if (snap.has_tracked && snap.scene) {
		scene_source = obs_weak_source_get_source(snap.scene);
		if (scene_source)
			scene = obs_scene_from_source(scene_source);
	}

	for (const RoiRegionEntry &entry : snap.entries) {
		if (!entry.is_tracked) {
			canvas.insert(canvas.end(), entry.static_rects.begin(),
				      entry.static_rects.end());
			continue;
		}

		if (!scene)
			continue;

		obs_encoder_roi roi;
		bool ok;
		if (entry.pinned) {
			ok = RoiResolvePinnedRect(scene, entry.item_id,
						  entry.off_x, entry.off_y,
						  entry.pin_w, entry.pin_h,
						  entry.priority, roi);
		} else {
			ok = RoiResolveTrackedRect(scene, entry.item_id,
						   entry.priority, roi);
		}
		if (!ok)
			continue;

		if (entry.smoothing_type != kRoiSmoothingNone &&
		    entry.smoothing_steps > 1 &&
		    entry.smoothing_priority != entry.priority) {
			RoiSmoothExpand(canvas, roi, entry.smoothing_type,
					entry.smoothing_steps,
					entry.smoothing_priority);
		} else {
			canvas.push_back(roi);
		}
	}

	return canvas;
}

std::vector<obs_encoder_roi>
RoiTracker::EvaluateOutputRects(const RoiSnapshot &snap)
{
	std::vector<obs_encoder_roi> out;

	if (!snap.base_w || !snap.base_h || !snap.out_w || !snap.out_h)
		return out;

	std::vector<obs_encoder_roi> canvas = BuildCanvasRects(snap);
	if (canvas.empty())
		return out;

	const double scale_x = (double)snap.out_w / (double)snap.base_w;
	const double scale_y = (double)snap.out_h / (double)snap.base_h;

	out.reserve(canvas.size());

	for (const obs_encoder_roi &roi : canvas) {
		/* Normalize (inverted rects underflow uint32 in libobs) */
		uint32_t left = std::min(roi.left, roi.right);
		uint32_t right = std::max(roi.left, roi.right);
		uint32_t top = std::min(roi.top, roi.bottom);
		uint32_t bottom = std::max(roi.top, roi.bottom);

		/* Canvas -> output resolution, rounding outward so a region
		 * never shrinks below the user's intent */
		left = (uint32_t)std::floor(left * scale_x);
		top = (uint32_t)std::floor(top * scale_y);
		right = (uint32_t)std::ceil(right * scale_x);
		bottom = (uint32_t)std::ceil(bottom * scale_y);

		/* Align outward to block size */
		left -= left % kBlockAlign;
		top -= top % kBlockAlign;
		if (right % kBlockAlign)
			right += kBlockAlign - (right % kBlockAlign);
		if (bottom % kBlockAlign)
			bottom += kBlockAlign - (bottom % kBlockAlign);

		/* Clamp to output bounds (QSV passes rects straight to the
		 * driver, so this matters) */
		right = std::min(right, snap.out_w);
		bottom = std::min(bottom, snap.out_h);
		left = std::min(left, right);
		top = std::min(top, bottom);

		/* libobs rejects regions smaller than 16x16 */
		if (right - left < kBlockAlign || bottom - top < kBlockAlign)
			continue;

		out.push_back({top, bottom, left, right, roi.priority});
	}

	/* Safety cap (user-disableable); QSV drops regions beyond 256 with a
	 * per-frame warning of its own */
	if (snap.max_regions && out.size() > snap.max_regions) {
		blog(LOG_WARNING,
		     "[obs-roi-ui] %zu regions after expansion, capping at %u",
		     out.size(), snap.max_regions);
		out.resize(snap.max_regions);
	}

	return out;
}

void RoiTracker::Apply(const RoiSnapshot &snap,
		       std::vector<obs_encoder_roi> &&rects, bool force,
		       bool rate_limited)
{
	/* Apply runs on the UI thread (ApplyNow) and the graphics thread
	 * (Tick); serialise everything, including the clear+add sequences so
	 * two applies can never interleave on one encoder. */
	std::lock_guard<std::mutex> lock(apply_mutex);

	if (halted.load())
		return;

	retry_pending = false;

	/* Drop state for encoders that no longer exist */
	states.erase(std::remove_if(states.begin(), states.end(),
				    [](const EncoderState &st) {
					    OBSEncoderAutoRelease enc =
						    obs_weak_encoder_get_encoder(
							    st.weak);
					    return !enc;
				    }),
		     states.end());

	/* Resolve weak refs; the strong refs also keep the encoders alive
	 * for the duration of the apply */
	std::vector<OBSEncoderAutoRelease> strong;
	std::vector<obs_encoder_t *> encoders;
	for (const OBSWeakEncoder &weak : snap.encoders) {
		obs_encoder_t *enc = obs_weak_encoder_get_encoder(weak);
		if (!enc)
			continue;
		/* Dedupe (e.g. shared streaming/recording encoder) */
		if (std::find(encoders.begin(), encoders.end(), enc) !=
		    encoders.end()) {
			obs_encoder_release(enc);
			continue;
		}
		strong.emplace_back(enc);
		encoders.push_back(enc);
	}

	const uint64_t now = os_gettime_ns();
	size_t applied_to = 0;
	std::string applied_names;

	for (obs_encoder_t *enc : encoders) {
		auto it = std::find_if(
			states.begin(), states.end(),
			[enc](const EncoderState &st) {
				return obs_weak_encoder_references_encoder(
					st.weak, enc);
			});
		if (it == states.end()) {
			EncoderState st;
			st.weak = OBSGetWeakRef(enc);
			st.amf = RoiIsAmfEncoder(enc);
			st.name = SafeStr(obs_encoder_get_name(enc));
			st.id = SafeStr(obs_encoder_get_id(enc));
			states.push_back(std::move(st));
			it = states.end() - 1;
		}
		EncoderState &st = *it;

		const bool active = obs_encoder_active(enc);
		if (st.amf && !active) {
			st.locked = false;
			st.lock_logged = false;
		}

		/* Nothing applied yet and nothing to apply counts as equal */
		const bool same = st.has_applied
					  ? RectsEqual(rects, st.applied)
					  : rects.empty();

		bool lock_now = false;
		bool safe_path = false;
		if (st.amf && active && !snap.amf_live_updates) {
			/* AMF safe mode: while encoding, the first non-empty
			 * region set is applied and then frozen until the
			 * output stops. */
			safe_path = true;
			if (rects.empty()) {
				/* Clearing is always allowed: with no ROI set,
				 * OBS's AMF encoder stops attaching the ROI map
				 * at all. It does not consume or release the
				 * lock. */
				if (same)
					continue;
			} else if (st.locked) {
				if (!same && !st.lock_logged) {
					blog(LOG_INFO,
					     "[obs-roi-ui] AMF safe mode: ignoring ROI change for '%s' (%s) while it is encoding; "
					     "it will apply when the output restarts",
					     st.name.c_str(), st.id.c_str());
					st.lock_logged = true;
				}
				continue;
			} else {
				st.locked = true;
				lock_now = true;
				if (same) {
					blog(LOG_INFO,
					     "[obs-roi-ui] AMF safe mode: ROI locked for '%s' (%s) with %zu regions until the output stops",
					     st.name.c_str(), st.id.c_str(),
					     st.applied.size());
					continue;
				}
			}
		} else if (same && !force) {
			continue;
		}

		if (!safe_path) {
			uint64_t interval = 0;
			if (st.amf && active)
				interval = snap.amf_min_interval_ns;
			else if (rate_limited)
				interval = snap.min_interval_ns;

			if (interval && now - st.last_apply_ns < interval) {
				retry_pending = true; /* tick retries later */
				continue;
			}
		}

		obs_encoder_clear_roi(enc);
		size_t accepted = 0;
		for (const obs_encoder_roi &roi : rects) {
			if (obs_encoder_add_roi(enc, &roi))
				accepted++;
		}
		if (accepted != rects.size())
			blog(LOG_WARNING,
			     "[obs-roi-ui] encoder '%s' rejected %zu of %zu regions",
			     st.name.c_str(), rects.size() - accepted,
			     rects.size());

		st.applied = rects;
		st.has_applied = true;
		st.last_apply_ns = now;

		if (lock_now)
			blog(LOG_INFO,
			     "[obs-roi-ui] AMF safe mode: ROI locked for '%s' (%s) with %zu regions until the output stops; "
			     "live updates disabled",
			     st.name.c_str(), st.id.c_str(), rects.size());

		applied_to++;
		if (!applied_names.empty())
			applied_names += ", ";
		applied_names += st.name + " (" + st.id + ")";
	}

	/* INFO so normal user logs show when ROI changed relative to any
	 * encoder error; rate limited for live tracking. */
	if (applied_to && now - last_log_ns >= 2000000000ULL) {
		float pmin = 0.0f, pmax = 0.0f;
		if (!rects.empty()) {
			pmin = pmax = rects[0].priority;
			for (const obs_encoder_roi &roi : rects) {
				pmin = std::min(pmin, roi.priority);
				pmax = std::max(pmax, roi.priority);
			}
		}
		blog(LOG_INFO,
		     "[obs-roi-ui] applied %zu regions (priority %.2f..%.2f) to: %s",
		     rects.size(), pmin, pmax, applied_names.c_str());
		last_log_ns = now;
	}

	UpdateMarkerLocked();
}

void RoiTracker::ApplyNow(bool force)
{
	std::shared_ptr<const RoiSnapshot> snap;
	{
		std::lock_guard<std::mutex> lock(snapshot_mutex);
		snap = snapshot;
	}
	if (!snap)
		return;

	/* UI-driven applies are not rate limited (they're infrequent and
	 * must not be silently dropped); per-frame tick applies are. Active
	 * AMF encoders are always locked or rate limited. */
	Apply(*snap, EvaluateOutputRects(*snap), force, false);
}

void RoiTracker::Tick(void *param, float)
{
	auto self = static_cast<RoiTracker *>(param);

	if (self->halted.load())
		return;

	std::shared_ptr<const RoiSnapshot> snap;
	{
		std::lock_guard<std::mutex> lock(self->snapshot_mutex);
		snap = self->snapshot;
	}

	/* Static-only configurations are fully handled by UI-driven applies,
	 * unless one of them was deferred by a rate limit */
	if (!snap || (!snap->has_tracked && !self->retry_pending.load()))
		return;

	self->Apply(*snap, EvaluateOutputRects(*snap), false, true);
}

/*
 * Watchdog / diagnostics
 */

RoiAppliedInfo RoiTracker::GetAppliedInfo()
{
	std::lock_guard<std::mutex> lock(apply_mutex);

	RoiAppliedInfo info;
	for (const EncoderState &st : states) {
		if (!st.has_applied || st.applied.empty())
			continue;
		OBSEncoderAutoRelease enc =
			obs_weak_encoder_get_encoder(st.weak);
		if (!enc)
			continue;
		if (!info.encoders.empty())
			info.encoders += ", ";
		info.encoders += st.name + " (" + st.id + ")";
		info.region_count =
			std::max(info.region_count, st.applied.size());
		info.any_amf |= st.amf;
	}
	return info;
}

RoiAppliedInfo RoiTracker::Halt(const char *reason)
{
	std::lock_guard<std::mutex> lock(apply_mutex);

	RoiAppliedInfo info;
	halted = true;
	retry_pending = false;

	for (EncoderState &st : states) {
		OBSEncoderAutoRelease enc =
			obs_weak_encoder_get_encoder(st.weak);
		if (enc && st.has_applied && !st.applied.empty()) {
			if (!info.encoders.empty())
				info.encoders += ", ";
			info.encoders += st.name + " (" + st.id + ")";
			info.region_count =
				std::max(info.region_count, st.applied.size());
			info.any_amf |= st.amf;
			obs_encoder_clear_roi(enc);
		}
		st.applied.clear();
		st.has_applied = false;
		st.locked = false;
		st.lock_logged = false;
	}

	blog(LOG_ERROR,
	     "[obs-roi-ui] ROI halted (%s). Regions were cleared from: %s (%zu regions). "
	     "Re-enable ROI in the editor to resume.",
	     SafeStr(reason),
	     info.encoders.empty() ? "<none>" : info.encoders.c_str(),
	     info.region_count);

	UpdateMarkerLocked();
	return info;
}

void RoiTracker::Resume()
{
	if (halted.exchange(false))
		blog(LOG_INFO, "[obs-roi-ui] ROI resumed");
}

void RoiTracker::OutputsChanged()
{
	std::lock_guard<std::mutex> lock(apply_mutex);

	for (EncoderState &st : states) {
		OBSEncoderAutoRelease enc =
			obs_weak_encoder_get_encoder(st.weak);
		if (!enc || !obs_encoder_active(enc)) {
			st.locked = false;
			st.lock_logged = false;
		}
	}
	UpdateMarkerLocked();
}

static std::string MarkerPath()
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	char *path = obs_module_config_path("roi-active.marker");
	std::string result = path ? path : "";
	bfree(path);
	return result;
}

bool RoiMarkerExists()
{
	const std::string path = MarkerPath();
	return !path.empty() && os_file_exists(path.c_str());
}

void RoiTracker::UpdateMarkerLocked()
{
	bool want = false;
	for (const EncoderState &st : states) {
		if (!st.amf || !st.has_applied || st.applied.empty())
			continue;
		OBSEncoderAutoRelease enc =
			obs_weak_encoder_get_encoder(st.weak);
		if (enc && obs_encoder_active(enc)) {
			want = true;
			break;
		}
	}

	if (want == marker_present)
		return;

	const std::string path = MarkerPath();
	if (path.empty())
		return;

	if (want)
		os_quick_write_utf8_file(path.c_str(), "1", 1, false);
	else
		os_unlink(path.c_str());
	marker_present = want;
}

void RoiTracker::RemoveMarker()
{
	std::lock_guard<std::mutex> lock(apply_mutex);
	const std::string path = MarkerPath();
	if (!path.empty())
		os_unlink(path.c_str());
	marker_present = false;
}

void RoiTracker::Start()
{
	if (started)
		return;
	obs_add_tick_callback(Tick, this);
	started = true;
}

void RoiTracker::Stop()
{
	if (!started)
		return;
	obs_remove_tick_callback(Tick, this);
	started = false;
}

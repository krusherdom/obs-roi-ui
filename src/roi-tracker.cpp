#include "roi-tracker.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <algorithm>
#include <cmath>

static constexpr uint32_t kBlockAlign = 16; /* H.264 as baseline */

static RoiTracker tracker_instance;

RoiTracker *GetRoiTracker()
{
	return &tracker_instance;
}

static bool RoiEqual(const obs_encoder_roi &a, const obs_encoder_roi &b)
{
	return a.top == b.top && a.bottom == b.bottom && a.left == b.left &&
	       a.right == b.right && a.priority == b.priority;
}

void RoiTracker::Publish(std::shared_ptr<const RoiSnapshot> snap)
{
	std::lock_guard<std::mutex> lock(snapshot_mutex);
	snapshot = std::move(snap);
}

std::vector<obs_encoder_roi>
RoiTracker::EvaluateOutputRects(const RoiSnapshot &snap)
{
	std::vector<obs_encoder_roi> out;

	if (!snap.enabled || snap.canvas_rects.empty())
		return out;
	if (!snap.base_w || !snap.base_h || !snap.out_w || !snap.out_h)
		return out;

	const double scale_x = (double)snap.out_w / (double)snap.base_w;
	const double scale_y = (double)snap.out_h / (double)snap.base_h;

	out.reserve(snap.canvas_rects.size());

	for (const obs_encoder_roi &roi : snap.canvas_rects) {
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

	/* QSV drops regions beyond 256 with a per-frame warning; cap here */
	if (out.size() > 256) {
		blog(LOG_WARNING,
		     "[obs-roi-ui] %zu regions after expansion, capping at 256",
		     out.size());
		out.resize(256);
	}

	return out;
}

void RoiTracker::Apply(const RoiSnapshot &snap,
		       std::vector<obs_encoder_roi> &&rects, bool force,
		       bool rate_limited)
{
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

	const bool same_rects =
		rects.size() == last_applied.size() &&
		std::equal(rects.begin(), rects.end(), last_applied.begin(),
			   RoiEqual);
	const bool changed = force || !same_rects || encoders != last_encoders;
	if (!changed)
		return;

	const uint64_t now = os_gettime_ns();
	if (rate_limited && now - last_apply_ns < snap.min_interval_ns)
		return; /* the tick retries on a later frame */

	for (obs_encoder_t *enc : encoders) {
		obs_encoder_clear_roi(enc);
		for (const obs_encoder_roi &roi : rects)
			obs_encoder_add_roi(enc, &roi);
	}

	blog(LOG_DEBUG, "[obs-roi-ui] applied %zu regions to %zu encoders",
	     rects.size(), encoders.size());

	last_applied = std::move(rects);
	last_encoders = std::move(encoders);
	last_apply_ns = now;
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
	 * must not be silently dropped); per-frame tick applies are. */
	Apply(*snap, EvaluateOutputRects(*snap), force, false);
}

void RoiTracker::Tick(void *param, float)
{
	auto self = static_cast<RoiTracker *>(param);

	std::shared_ptr<const RoiSnapshot> snap;
	{
		std::lock_guard<std::mutex> lock(self->snapshot_mutex);
		snap = self->snapshot;
	}
	if (!snap)
		return;

	self->Apply(*snap, EvaluateOutputRects(*snap), false, true);
}

void RoiTracker::Start()
{
	if (started)
		return;
	/* Registered in Phase 3 when tracked (per-frame) regions arrive;
	 * kept here so Stop() is always safe to call. */
	started = true;
}

void RoiTracker::Stop()
{
	if (!started)
		return;
	started = false;
}

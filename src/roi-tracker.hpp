#pragma once

#include <obs.hpp>

#include <memory>
#include <mutex>
#include <vector>

/* Immutable snapshot of everything the encoder-apply path needs. Built and
 * published by the UI thread; consumed by ApplyNow() (Phase 2, UI thread) and
 * later by the graphics-thread tick callback (Phase 3). */
struct RoiSnapshot {
	/* Ordered, pre-expanded regions in canvas (base resolution) space.
	 * Order matters: earliest entry wins overlaps (libobs semantics). */
	std::vector<obs_encoder_roi> canvas_rects;

	/* ROI-capable encoders to apply to (deduplicated). */
	std::vector<OBSWeakEncoder> encoders;

	uint32_t base_w = 0, base_h = 0; /* canvas resolution */
	uint32_t out_w = 0, out_h = 0;   /* output (scaled) resolution */

	bool enabled = false;

	/* Minimum interval between encoder applies (x264 rebuilds its ROI
	 * map on every change and leaks the old one, so don't spam it). */
	uint64_t min_interval_ns = 200000000ULL;
};

/* Single writer of encoder ROI state. All mutations funnel through a
 * published snapshot; encoders are only touched when the effective region
 * list or encoder set actually changed (change gate). */
class RoiTracker {
public:
	void Publish(std::shared_ptr<const RoiSnapshot> snap);

	/* Evaluate + apply immediately on the calling (UI) thread.
	 * force skips the change gate (e.g. after a stream just started). */
	void ApplyNow(bool force = false);

	void Start(); /* registers the tick callback (Phase 3) */
	void Stop();

private:
	static void Tick(void *param, float seconds);

	/* Scale canvas rects to output resolution, align outward to 16px
	 * blocks, clamp to output bounds, drop degenerate rects. */
	static std::vector<obs_encoder_roi>
	EvaluateOutputRects(const RoiSnapshot &snap);

	void Apply(const RoiSnapshot &snap, std::vector<obs_encoder_roi> &&rects,
		   bool force, bool rate_limited);

	std::mutex snapshot_mutex;
	std::shared_ptr<const RoiSnapshot> snapshot;

	/* Only touched by the applying thread */
	std::vector<obs_encoder_roi> last_applied;
	std::vector<obs_encoder_t *> last_encoders;
	uint64_t last_apply_ns = 0;
	bool started = false;
};

RoiTracker *GetRoiTracker();

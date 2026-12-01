#pragma once

#include <obs.hpp>

#include <atomic>
#include <memory>
#include <string>
#include <mutex>
#include <vector>

/* Smoothing modes, must match RoiEditor::Smoothing */
enum RoiSmoothingType {
	kRoiSmoothingNone = 0,
	kRoiSmoothingInside,
	kRoiSmoothingOutside,
	kRoiSmoothingEdge,
};

/* One configured region, in list (priority) order. Static regions carry
 * their fully expanded canvas-space rects; tracked regions (Scene Item, or
 * Manual pinned to an item) carry a descriptor that is resolved against the
 * live scene every evaluation. */
struct RoiRegionEntry {
	bool is_tracked = false;

	std::vector<obs_encoder_roi> static_rects;

	/* Tracked descriptor */
	int64_t item_id = -1;
	bool pinned = false; /* Manual region pinned with offset/size */
	int32_t off_x = 0, off_y = 0;
	uint32_t pin_w = 0, pin_h = 0;
	float priority = 0.0f;
	int smoothing_type = kRoiSmoothingNone;
	int smoothing_steps = 0;
	float smoothing_priority = 0.0f;
};

/* Immutable snapshot of everything the encoder-apply path needs. Built and
 * published by the UI thread; consumed on the UI thread (ApplyNow) and by
 * the graphics-thread tick callback for live tracking. */
struct RoiSnapshot {
	OBSWeakSource scene; /* current program scene (for tracked entries) */
	std::vector<RoiRegionEntry> entries;
	bool has_tracked = false;

	/* ROI-capable encoders to apply to (deduplicated). */
	std::vector<OBSWeakEncoder> encoders;

	uint32_t base_w = 0, base_h = 0; /* canvas resolution */
	uint32_t out_w = 0, out_h = 0;   /* output (scaled) resolution */

	bool enabled = false;

	/* Cap on applied regions (0 = unlimited). Defaults to the editor's
	 * safety limit; some encoders (QSV) drop regions beyond 256. */
	uint32_t max_regions = 250;

	/* Minimum interval between tick-driven applies (x264 rebuilds its
	 * ROI map on every change and leaks the old one, so don't spam it). */
	uint64_t min_interval_ns = 200000000ULL;

	/* AMD AMF encoders: when false (default, "safe mode"), the first
	 * non-empty region set applied to an *active* AMF encoder is frozen
	 * until the output stops (clears are always allowed). ROI on AMF has
	 * been reported to fail with SubmitInput AMF_FAIL or freeze OBS on
	 * Radeon GPUs; repeated mid-encode changes are suspected to make this
	 * worse (OBS rewrites one shared ROI map surface in place). When true,
	 * live updates are allowed but rate limited to amf_min_interval_ns. */
	bool amf_live_updates = false;
	uint64_t amf_min_interval_ns = 2000000000ULL;
};

/* Information about what is currently applied, for diagnostics and bug
 * reports. */
struct RoiAppliedInfo {
	std::string encoders; /* "name (id), ..." of encoders holding ROI */
	size_t region_count = 0;
	bool any_amf = false;
};

/* Single writer of encoder ROI state. All mutations funnel through a
 * published snapshot; encoders are only touched when the effective region
 * list for that encoder actually changed (per-encoder change gate).
 *
 * Apply() is called from both the UI thread (ApplyNow) and the graphics
 * thread (Tick), so all apply state is guarded by apply_mutex. */
class RoiTracker {
public:
	void Publish(std::shared_ptr<const RoiSnapshot> snap);

	/* Evaluate + apply immediately on the calling (UI) thread.
	 * force skips the change gate (but never the AMF safe-mode lock). */
	void ApplyNow(bool force = false);

	void Start(); /* registers the per-frame tick callback */
	void Stop();

	/* Watchdog: clear ROI from every encoder this tracker touched and stop
	 * applying until Resume(). Safe to call from any thread. Returns info
	 * about what was applied at the time of the halt. */
	RoiAppliedInfo Halt(const char *reason);
	void Resume();
	bool IsHalted() const { return halted.load(); }

	RoiAppliedInfo GetAppliedInfo();

	/* Call when an output started or stopped: resets the AMF safe-mode lock
	 * of encoders that are no longer active and re-evaluates the marker. */
	void OutputsChanged();

	/* Unclean-exit marker: exists while ROI is applied to an active AMF
	 * encoder, so a freeze/crash can be detected on the next launch. */
	void RemoveMarker();

private:
	static void Tick(void *param, float seconds);

	static std::vector<obs_encoder_roi>
	BuildCanvasRects(const RoiSnapshot &snap);

	/* Scale canvas rects to output resolution, align outward to 16px
	 * blocks, clamp to output bounds, drop degenerate rects. */
	static std::vector<obs_encoder_roi>
	EvaluateOutputRects(const RoiSnapshot &snap);

	void Apply(const RoiSnapshot &snap, std::vector<obs_encoder_roi> &&rects,
		   bool force, bool rate_limited);

	void UpdateMarkerLocked();

	std::mutex snapshot_mutex;
	std::shared_ptr<const RoiSnapshot> snapshot;

	/* Per-encoder apply state, guarded by apply_mutex */
	struct EncoderState {
		OBSWeakEncoder weak;
		std::vector<obs_encoder_roi> applied;
		bool has_applied = false;
		bool amf = false;
		/* AMF safe mode: ROI frozen for the current activation */
		bool locked = false;
		bool lock_logged = false;
		uint64_t last_apply_ns = 0;
		std::string name, id;
	};

	std::mutex apply_mutex;
	std::vector<EncoderState> states;
	uint64_t last_log_ns = 0;
	bool marker_present = false;

	std::atomic<bool> halted{false};
	/* Set when an apply was skipped by a rate limit; the tick retries */
	std::atomic<bool> retry_pending{false};
	bool started = false;
};

bool RoiIsAmfEncoder(obs_encoder_t *encoder);

/* True if the unclean-exit marker from a previous session exists */
bool RoiMarkerExists();

RoiTracker *GetRoiTracker();

/* Shared region geometry helpers (used by the editor preview paths and the
 * tracker so encoder and preview geometry cannot diverge) */

/* Find a scene item by id, descending into groups. parent_group receives the
 * containing group item (or nullptr for top-level items). */
obs_sceneitem_t *RoiFindSceneItemRecursive(obs_scene_t *scene, int64_t id,
					   obs_sceneitem_t **parent_group);

/* Canvas-space AABB of a scene item (group-aware, includes scale/rotation/
 * crop). Returns false if the item is missing or not visible. */
bool RoiResolveTrackedRect(obs_scene_t *scene, int64_t item_id, float priority,
			   obs_encoder_roi &out);

/* Rect for a Manual region pinned to a scene item: item AABB top-left plus
 * offset, fixed size. Returns false if the item is missing or hidden. */
bool RoiResolvePinnedRect(obs_scene_t *scene, int64_t item_id, int32_t off_x,
			  int32_t off_y, uint32_t width, uint32_t height,
			  float priority, obs_encoder_roi &out);

/* Split a region into multiple fading rects based on the smoothing mode
 * (moved from the editor so the tracker can expand tracked regions). */
void RoiSmoothExpand(std::vector<obs_encoder_roi> &regions,
		     const obs_encoder_roi &roi, int smoothing_type, int steps,
		     double edge_priority);

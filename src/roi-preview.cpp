#include "roi-preview.hpp"

#ifdef BUILD_STANDALONE
#include "external/display-helpers.hpp"
#else
#include "display-helpers.hpp"
#endif

#include <obs.h>

#include <QMouseEvent>

#include <algorithm>
#include <cmath>

/* Matches OBS's own preview: 4px handles, 6px (logical) pick radius */
static constexpr float kHandleSelRadius = 6.0f;
static constexpr int kMinRegionSize = 16; /* libobs minimum */
static constexpr int kClickTolerance = 2; /* px of drag that still counts as a click */

RoiPreview::RoiPreview(QWidget *parent, Qt::WindowFlags flags)
	: OBSQTDisplay(parent, flags)
{
	setMouseTracking(true);
	setFocusPolicy(Qt::ClickFocus);
}

void RoiPreview::SetOverlayRegions(std::vector<OverlayRegion> newRegions)
{
	regions = std::move(newRegions);
}

/* Recomputed fresh per event (OBSBasicInteraction pattern): no cached state
 * that can go stale across DPI or size changes. */
bool RoiPreview::ToCanvas(const QPointF &widgetPos, QPointF &canvasPos,
			  float &pickRadius) const
{
	obs_video_info ovi;
	if (!obs_get_video_info(&ovi))
		return false;

	const_cast<RoiPreview *>(this)->canvasWidth = ovi.base_width;
	const_cast<RoiPreview *>(this)->canvasHeight = ovi.base_height;

	const float dpr = (float)devicePixelRatioF();
	QSize size = GetPixelSize(const_cast<RoiPreview *>(this));

	int viewX, viewY;
	float scale;
	GetScaleAndCenterPos(ovi.base_width, ovi.base_height, size.width(),
			     size.height(), viewX, viewY, scale);

	if (scale <= 0.0f)
		return false;

	canvasPos.setX((widgetPos.x() * dpr - viewX) / scale);
	canvasPos.setY((widgetPos.y() * dpr - viewY) / scale);
	pickRadius = kHandleSelRadius * dpr / scale;

	return true;
}

uint32_t RoiPreview::HandlesAt(const QRectF &rect, const QPointF &pos,
			       float radius) const
{
	/* Reject positions not near the rect at all */
	if (pos.x() < rect.left() - radius ||
	    pos.x() > rect.right() + radius ||
	    pos.y() < rect.top() - radius || pos.y() > rect.bottom() + radius)
		return 0;

	uint32_t flags = 0;
	if (std::abs(pos.x() - rect.left()) < radius)
		flags |= HandleLeft;
	else if (std::abs(pos.x() - rect.right()) < radius)
		flags |= HandleRight;
	if (std::abs(pos.y() - rect.top()) < radius)
		flags |= HandleTop;
	else if (std::abs(pos.y() - rect.bottom()) < radius)
		flags |= HandleBottom;

	/* Edge (non-corner) handles only trigger near their midpoint segment,
	 * matching the drawn 8-handle layout closely enough in practice. */
	return flags;
}

int RoiPreview::RegionIndexAt(const QPointF &pos, float radius,
			      uint32_t *handles) const
{
	if (handles)
		*handles = 0;

	/* Handles/center of the selected region take priority */
	for (size_t i = 0; i < regions.size(); i++) {
		const OverlayRegion &r = regions[i];
		if (!r.selected)
			continue;

		if (r.hasCenter) {
			QPointF d = pos - r.center;
			if (std::hypot(d.x(), d.y()) < radius * 2.0f) {
				if (handles)
					*handles = HandleLeft | HandleRight |
						   HandleTop | HandleBottom;
				return (int)i;
			}
		}

		if (r.movable) {
			uint32_t flags = HandlesAt(r.rect, pos, radius);
			if (flags) {
				if (handles)
					*handles = flags;
				return (int)i;
			}
		}
	}

	/* Body hits, topmost (list order = priority order) first */
	for (size_t i = 0; i < regions.size(); i++) {
		if (regions[i].rect.contains(pos))
			return (int)i;
	}

	return -1;
}

void RoiPreview::UpdateHoverCursor(const QPointF &pos, float radius)
{
	uint32_t flags = 0;
	int idx = RegionIndexAt(pos, radius, &flags);

	if (idx < 0) {
		setCursor(Qt::CrossCursor); /* empty space: drag to create */
		return;
	}

	const OverlayRegion &r = regions[idx];

	if (r.hasCenter && flags) {
		setCursor(Qt::SizeAllCursor);
		return;
	}

	if (!r.movable) {
		setCursor(Qt::ArrowCursor);
		return;
	}

	switch (flags) {
	case HandleLeft | HandleTop:
	case HandleRight | HandleBottom:
		setCursor(Qt::SizeFDiagCursor);
		break;
	case HandleRight | HandleTop:
	case HandleLeft | HandleBottom:
		setCursor(Qt::SizeBDiagCursor);
		break;
	case HandleLeft:
	case HandleRight:
		setCursor(Qt::SizeHorCursor);
		break;
	case HandleTop:
	case HandleBottom:
		setCursor(Qt::SizeVerCursor);
		break;
	default:
		setCursor(Qt::SizeAllCursor);
		break;
	}
}

QRect RoiPreview::NormalizedDragRect(const QPointF &a, const QPointF &b) const
{
	QRectF rect(QPointF(std::min(a.x(), b.x()), std::min(a.y(), b.y())),
		    QPointF(std::max(a.x(), b.x()), std::max(a.y(), b.y())));
	rect = ClampRect(rect);
	return rect.toRect();
}

QRectF RoiPreview::ClampRect(QRectF rect) const
{
	if (!canvasWidth || !canvasHeight)
		return rect;

	if (rect.left() < 0)
		rect.moveLeft(0);
	if (rect.top() < 0)
		rect.moveTop(0);
	if (rect.right() > canvasWidth)
		rect.moveRight(canvasWidth);
	if (rect.bottom() > canvasHeight)
		rect.moveBottom(canvasHeight);

	/* If it's larger than the canvas, clip instead of moving */
	rect = rect.intersected(QRectF(0, 0, canvasWidth, canvasHeight));
	return rect;
}

void RoiPreview::mousePressEvent(QMouseEvent *event)
{
	if (event->button() != Qt::LeftButton) {
		OBSQTDisplay::mousePressEvent(event);
		return;
	}

	QPointF pos;
	float radius;
	if (!ToCanvas(event->position(), pos, radius)) {
		OBSQTDisplay::mousePressEvent(event);
		return;
	}

	dragStart = lastPos = pos;

	uint32_t flags = 0;
	int idx = RegionIndexAt(pos, radius, &flags);

	if (idx < 0) {
		mode = DragMode::Create;
		dragId.clear();
	} else {
		const OverlayRegion &r = regions[idx];
		dragId = r.id;
		dragOrigin = r.rect;

		if (!r.selected)
			emit SelectRegion(r.id);

		if (r.hasCenter && flags) {
			mode = DragMode::MoveCenter;
		} else if (r.movable && flags) {
			mode = DragMode::Resize;
			dragHandles = flags;
		} else if (r.movable && r.selected) {
			mode = DragMode::Move;
		} else {
			/* Selection click only (or not movable) */
			mode = r.movable ? DragMode::Move : DragMode::None;
		}
	}

	OBSQTDisplay::mousePressEvent(event);
}

void RoiPreview::mouseMoveEvent(QMouseEvent *event)
{
	QPointF pos;
	float radius;
	if (!ToCanvas(event->position(), pos, radius)) {
		OBSQTDisplay::mouseMoveEvent(event);
		return;
	}

	if (mode == DragMode::None) {
		UpdateHoverCursor(pos, radius);
		OBSQTDisplay::mouseMoveEvent(event);
		return;
	}

	switch (mode) {
	case DragMode::Create:
		emit RubberBandChanged(NormalizedDragRect(dragStart, pos));
		break;
	case DragMode::Move: {
		QRectF rect = dragOrigin.translated(pos - dragStart);
		rect = ClampRect(rect);
		emit RegionEdited(dragId, rect.toRect(), false);
		break;
	}
	case DragMode::Resize: {
		QRectF rect = dragOrigin;
		if (dragHandles & HandleLeft)
			rect.setLeft(pos.x());
		if (dragHandles & HandleRight)
			rect.setRight(pos.x());
		if (dragHandles & HandleTop)
			rect.setTop(pos.y());
		if (dragHandles & HandleBottom)
			rect.setBottom(pos.y());

		rect = rect.normalized();
		if (rect.width() < kMinRegionSize)
			rect.setWidth(kMinRegionSize);
		if (rect.height() < kMinRegionSize)
			rect.setHeight(kMinRegionSize);
		rect = ClampRect(rect);

		emit RegionEdited(dragId, rect.toRect(), false);
		break;
	}
	case DragMode::MoveCenter: {
		QPointF p = pos;
		p.setX(std::clamp(p.x(), 0.0, (double)canvasWidth));
		p.setY(std::clamp(p.y(), 0.0, (double)canvasHeight));
		emit CenterEdited(dragId, p.toPoint(), false);
		break;
	}
	default:
		break;
	}

	lastPos = pos;
	OBSQTDisplay::mouseMoveEvent(event);
}

void RoiPreview::mouseReleaseEvent(QMouseEvent *event)
{
	if (event->button() != Qt::LeftButton || mode == DragMode::None) {
		OBSQTDisplay::mouseReleaseEvent(event);
		return;
	}

	QPointF pos;
	float radius;
	if (!ToCanvas(event->position(), pos, radius))
		pos = lastPos;

	const QPointF moved = pos - dragStart;
	const bool wasClick = std::abs(moved.x()) <= kClickTolerance &&
			      std::abs(moved.y()) <= kClickTolerance;

	switch (mode) {
	case DragMode::Create: {
		emit RubberBandChanged(QRect());
		if (wasClick) {
			emit DeselectRegions();
			break;
		}
		QRect rect = NormalizedDragRect(dragStart, pos);
		if (rect.width() < kMinRegionSize)
			rect.setWidth(kMinRegionSize);
		if (rect.height() < kMinRegionSize)
			rect.setHeight(kMinRegionSize);
		emit CreateRegion(rect);
		break;
	}
	case DragMode::Move: {
		QRectF rect = ClampRect(dragOrigin.translated(moved));
		emit RegionEdited(dragId, rect.toRect(), true);
		break;
	}
	case DragMode::Resize: {
		QRectF rect = dragOrigin;
		if (dragHandles & HandleLeft)
			rect.setLeft(pos.x());
		if (dragHandles & HandleRight)
			rect.setRight(pos.x());
		if (dragHandles & HandleTop)
			rect.setTop(pos.y());
		if (dragHandles & HandleBottom)
			rect.setBottom(pos.y());

		rect = rect.normalized();
		if (rect.width() < kMinRegionSize)
			rect.setWidth(kMinRegionSize);
		if (rect.height() < kMinRegionSize)
			rect.setHeight(kMinRegionSize);
		rect = ClampRect(rect);

		emit RegionEdited(dragId, rect.toRect(), true);
		break;
	}
	case DragMode::MoveCenter: {
		QPointF p = pos;
		p.setX(std::clamp(p.x(), 0.0, (double)canvasWidth));
		p.setY(std::clamp(p.y(), 0.0, (double)canvasHeight));
		emit CenterEdited(dragId, p.toPoint(), true);
		break;
	}
	default:
		break;
	}

	mode = DragMode::None;
	dragHandles = 0;
	dragId.clear();

	OBSQTDisplay::mouseReleaseEvent(event);
}

void RoiPreview::leaveEvent(QEvent *event)
{
	if (mode == DragMode::None)
		unsetCursor();
	OBSQTDisplay::leaveEvent(event);
}

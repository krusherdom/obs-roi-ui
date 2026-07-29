#pragma once

#ifdef BUILD_STANDALONE
#include "external/qt-display.hpp"
#else
#include "qt-display.hpp"
#endif

#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QString>

#include <vector>

/* One entry per configured region of the displayed scene, in list (priority)
 * order. Built by the editor, hit-tested by RoiPreview on the UI thread and
 * drawn by the editor's display draw callback. Coordinates are canvas space. */
struct OverlayRegion {
	QString id;
	QRectF rect;
	int type = 0; /* RoiListItem::RoiItemType */
	bool selected = false;
	bool movable = false;
	bool hasCenter = false;
	QPointF center;
};

/* Preview display with direct-manipulation editing: drag on empty space to
 * create a Manual region, drag a region body to move it, drag its edge/corner
 * handles to resize, drag the Center Focus cross to move its center. */
class RoiPreview : public OBSQTDisplay {
	Q_OBJECT

public:
	explicit RoiPreview(QWidget *parent = nullptr,
			    Qt::WindowFlags flags = Qt::WindowFlags());

	void SetOverlayRegions(std::vector<OverlayRegion> newRegions);

signals:
	void SelectRegion(const QString &id);
	void DeselectRegions();
	/* canvasRect is normalized and clamped; final=true on mouse release */
	void RegionEdited(const QString &id, const QRect &canvasRect,
			  bool final);
	void CreateRegion(const QRect &canvasRect);
	void CenterEdited(const QString &id, const QPoint &canvasPos,
			  bool final);
	/* Live drag-create rectangle for overlay drawing; empty when done */
	void RubberBandChanged(const QRect &canvasRect);

protected:
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void mouseReleaseEvent(QMouseEvent *event) override;
	void leaveEvent(QEvent *event) override;

private:
	enum HandleFlag : uint32_t {
		HandleLeft = 1 << 0,
		HandleRight = 1 << 1,
		HandleTop = 1 << 2,
		HandleBottom = 1 << 3,
	};
	enum class DragMode { None, Create, Move, Resize, MoveCenter };

	/* Widget (logical) position -> canvas position. Returns false if the
	 * layout could not be determined. pickRadius is the screen-constant
	 * hit tolerance expressed in canvas units. */
	bool ToCanvas(const QPointF &widgetPos, QPointF &canvasPos,
		      float &pickRadius) const;

	uint32_t HandlesAt(const QRectF &rect, const QPointF &pos,
			   float radius) const;
	int RegionIndexAt(const QPointF &pos, float radius,
			  uint32_t *handles) const;
	void UpdateHoverCursor(const QPointF &pos, float radius);

	QRect NormalizedDragRect(const QPointF &a, const QPointF &b) const;
	QRectF ClampRect(QRectF rect) const;

	std::vector<OverlayRegion> regions;

	DragMode mode = DragMode::None;
	uint32_t dragHandles = 0;
	QString dragId;
	QPointF dragStart;  /* canvas, at press */
	QPointF lastPos;    /* canvas, previous move */
	QRectF dragOrigin;  /* region rect at press */
	uint32_t canvasWidth = 0, canvasHeight = 0;
};

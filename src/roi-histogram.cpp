#include "roi-histogram.hpp"

#include <obs-module.h>

#include <QHelpEvent>
#include <QPainter>
#include <QToolTip>

#include <algorithm>
#include <cmath>

/* Diverging palette, dark red -> gray -> bright green. Values chosen to be
 * clearly distinguishable at 25% steps and readable over darkened video. */
static constexpr float kBucketColors[kRoiBucketCount][3] = {
	{0.55f, 0.05f, 0.05f}, /* -100..-75 */
	{0.80f, 0.15f, 0.05f}, /* -75..-50  */
	{0.95f, 0.45f, 0.10f}, /* -50..-25  */
	{0.95f, 0.75f, 0.35f}, /* -25..0    */
	{0.28f, 0.28f, 0.30f}, /* none / 0  */
	{0.55f, 0.85f, 0.45f}, /* 0..+25    */
	{0.25f, 0.80f, 0.25f}, /* +25..+50  */
	{0.10f, 0.65f, 0.30f}, /* +50..+75  */
	{0.00f, 0.90f, 0.45f}, /* +75..+100 */
};

int RoiPriorityBucket(float priority)
{
	if (priority == 0.0f)
		return kRoiBucketNeutral;

	/* 1..4 steps away from neutral */
	int step = (int)std::ceil(std::min(std::abs(priority), 1.0f) / 0.25f);
	step = std::clamp(step, 1, 4);

	return priority < 0.0f ? kRoiBucketNeutral - step
			       : kRoiBucketNeutral + step;
}

void RoiBucketColor(int bucket, float rgb[3])
{
	bucket = std::clamp(bucket, 0, kRoiBucketCount - 1);
	rgb[0] = kBucketColors[bucket][0];
	rgb[1] = kBucketColors[bucket][1];
	rgb[2] = kBucketColors[bucket][2];
}

static QColor BucketQColor(int bucket)
{
	float rgb[3];
	RoiBucketColor(bucket, rgb);
	return QColor::fromRgbF(rgb[0], rgb[1], rgb[2]);
}

RoiHistogram::RoiHistogram(QWidget *parent) : QWidget(parent)
{
	setMinimumHeight(64);
	setMaximumHeight(64);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void RoiHistogram::SetData(
	const std::array<uint32_t, kRoiBucketCount> &newCounts,
	uint32_t newBlockSize)
{
	counts = newCounts;
	blockSize = newBlockSize;
	total = 0;
	for (uint32_t c : counts)
		total += c;
	update();
}

static constexpr int kRampHeight = 6;
static constexpr int kLabelHeight = 14;
static constexpr int kColumnGap = 2;

void RoiHistogram::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, false);

	const int w = width();
	const int h = height();
	const int barsBottom = h - kLabelHeight - kRampHeight;
	const double colWidth = (double)w / kRoiBucketCount;

	uint32_t maxCount = 1;
	for (uint32_t c : counts)
		maxCount = std::max(maxCount, c);

	for (int i = 0; i < kRoiBucketCount; i++) {
		const int x0 = (int)std::round(i * colWidth);
		const int x1 = (int)std::round((i + 1) * colWidth);
		const QColor col = BucketQColor(i);

		/* Color ramp strip */
		p.fillRect(x0, barsBottom, x1 - x0, kRampHeight, col);

		if (!counts[i])
			continue;

		/* sqrt scaling so the dominant "none" bucket doesn't
		 * flatten every other bar */
		const double share = std::sqrt((double)counts[i] /
					       (double)maxCount);
		const int barHeight =
			std::max((int)std::round(share * (barsBottom - 2)),
				 2);

		p.fillRect(x0 + kColumnGap, barsBottom - barHeight,
			   (x1 - x0) - kColumnGap * 2, barHeight, col);
	}

	/* Axis labels, theme-aware */
	p.setPen(palette().color(QPalette::WindowText));
	QFont f = font();
	f.setPointSizeF(f.pointSizeF() * 0.8);
	p.setFont(f);

	const int labelY = h - kLabelHeight;
	const struct {
		double pos; /* in buckets */
		const char *text;
		int align;
	} labels[] = {
		{0.0, "-100%", Qt::AlignLeft},
		{2.5, "-50%", Qt::AlignHCenter},
		{4.5, "0", Qt::AlignHCenter},
		{6.5, "+50%", Qt::AlignHCenter},
		{9.0, "+100%", Qt::AlignRight},
	};

	for (const auto &label : labels) {
		const int cx = (int)std::round(label.pos * colWidth);
		QRect r;
		if (label.align == Qt::AlignLeft)
			r = QRect(cx, labelY, 60, kLabelHeight);
		else if (label.align == Qt::AlignRight)
			r = QRect(cx - 60, labelY, 60, kLabelHeight);
		else
			r = QRect(cx - 30, labelY, 60, kLabelHeight);
		p.drawText(r, label.align | Qt::AlignVCenter,
			   QString::fromUtf8(label.text));
	}
}

int RoiHistogram::BucketAt(int x) const
{
	if (width() <= 0)
		return -1;
	int bucket = x * kRoiBucketCount / width();
	return std::clamp(bucket, 0, kRoiBucketCount - 1);
}

QString RoiHistogram::BucketLabel(int bucket) const
{
	if (bucket == kRoiBucketNeutral)
		return obs_module_text("ROI.Histogram.None");

	const int lo = (bucket - kRoiBucketNeutral) * 25 -
		       (bucket < kRoiBucketNeutral ? 0 : 25);
	const int hi = lo + 25;
	return QStringLiteral("%1%..%2%").arg(lo).arg(hi);
}

bool RoiHistogram::event(QEvent *event)
{
	if (event->type() == QEvent::ToolTip) {
		auto helpEvent = static_cast<QHelpEvent *>(event);
		const int bucket = BucketAt(helpEvent->pos().x());
		if (bucket >= 0 && total > 0) {
			const double pct =
				100.0 * (double)counts[bucket] / (double)total;
			QToolTip::showText(
				helpEvent->globalPos(),
				QString(obs_module_text(
						"ROI.Histogram.Tooltip"))
					.arg(BucketLabel(bucket))
					.arg(counts[bucket])
					.arg(pct, 0, 'f', 1),
				this);
		} else {
			QToolTip::hideText();
		}
		return true;
	}

	return QWidget::event(event);
}

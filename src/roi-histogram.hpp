#pragma once

#include <QWidget>

#include <array>
#include <cstdint>

/* Priority buckets: 9 slots covering [-100%, +100%] in 25% steps.
 * Index 4 is the combined "no region / 0%" slot; 0..3 negative, 5..8
 * positive. Single source of truth for both the stepped heatmap colors
 * (GPU) and the histogram legend (Qt). */
static constexpr int kRoiBucketCount = 9;
static constexpr int kRoiBucketNeutral = 4;

int RoiPriorityBucket(float priority);
void RoiBucketColor(int bucket, float rgb[3]);

/* Histogram strip: one column per bucket over a color ramp; bar height is
 * the sqrt-scaled share of screen blocks, exact counts in tooltips. */
class RoiHistogram : public QWidget {
	Q_OBJECT

public:
	explicit RoiHistogram(QWidget *parent = nullptr);

	void SetData(const std::array<uint32_t, kRoiBucketCount> &newCounts,
		     uint32_t blockSize);

protected:
	void paintEvent(QPaintEvent *event) override;
	bool event(QEvent *event) override;

private:
	int BucketAt(int x) const;
	QString BucketLabel(int bucket) const;

	std::array<uint32_t, kRoiBucketCount> counts = {};
	uint32_t blockSize = 16;
	uint32_t total = 0;
};

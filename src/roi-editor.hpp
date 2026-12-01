#pragma once

#include <memory>
#include <mutex>
#include <unordered_map>

#include <QDateTime>
#include <QFileSystemWatcher>

#include "roi-histogram.hpp"
#include "roi-preview.hpp"
#include "ui_roi-editor.h"

#include <obs.hpp>

class RoiListItem;
class QCloseEvent;

struct RoiData {
	/* Identity (stable across sessions) */
	QString id;
	QString name;
	int type = -1; // RoiListItem::RoiItemType
	/* Scene item type*/
	QString scene_item_name;
	int64_t scene_item_id = -1;
	/* Manual type: optional pin to a scene item */
	int64_t pin_item_id = -1;
	int32_t pin_offset_x = 0;
	int32_t pin_offset_y = 0;
	/* Manual type */
	uint32_t posX, posY, width, height;
	/* Center focus type */
	int64_t inner_radius_x;
	int64_t inner_radius_y;
	int64_t inner_steps;
	bool inner_lock = true;
	bool inner_circle;
	int64_t outer_radius_x;
	int64_t outer_radius_y;
	int64_t outer_steps;
	float outer_priority;
	bool outer_lock = true;
	int32_t center_x = -1;
	int32_t center_y = -1;
	/* Mask type */
	QString mask_path;
	/* Shared attributes */
	int smoothing_type;
	int smoothing_steps;
	float smoothing_priority;
	bool enabled;
	float priority;

	static RoiData fromObsData(obs_data_t *obj);
};
Q_DECLARE_METATYPE(RoiData)

class RoiEditor : public QDialog {
	Q_OBJECT

	enum Direction { Up, Down };

public:
	enum Smoothing { None, Inside, Outside, Edge };

	std::unique_ptr<Ui_ROIEditor> ui;
	RoiEditor(QWidget *parent);
	~RoiEditor()
	{
		obs_enter_graphics();
		gs_texrender_destroy(texRender);
		gs_samplerstate_destroy(pointSampler);
		gs_vertexbuffer_destroy(rectFill);
		obs_leave_graphics();
	}

	void ConnectSceneSignals();
	void LoadRoisFromOBSData(obs_data_t *obj);
	void SaveRoisToOBSData(obs_data_t *obj) const;

	/* Single entry point for hotkeys/automation. Mutates roi_data directly
	 * so it works while the dialog is closed; updates the list item if the
	 * region's scene is currently displayed. Returns true if the enabled
	 * state actually changed. */
	bool SetRegionEnabled(const QString &id, bool enabled);
	/* Returns borrowed obs_data for the region, or nullptr. Optionally
	 * outputs the scene UUID the region belongs to. */
	obs_data_t *FindRegionById(const QString &id,
				   std::string *scene_uuid = nullptr);

	/* Per-region enable/disable hotkey pairs, keyed by region id */
	void RegisterRegionHotkeys();
	void UnregisterRegionHotkeys();

	/* Accessors for the obs-websocket vendor API (UI thread only) */
	obs_data_array_t *EnumRegionsData(const char *scene_uuid); /* +1 ref */
	QString FindRegionIdByName(const QString &name);
	bool RoiGloballyEnabled() const;
	size_t TotalRegionCount() const;

	/* Watchdog notice (UI thread only). unclean_exit: the previous session
	 * ended while ROI was applied to an active AMF encoder. */
	void ShowErrorNotice(bool unclean_exit, const QString &output_name,
			     const QString &encoders, size_t region_count);
	void ForceAmfSafeMode();

public slots:
	void ShowHideDialog();
	void UpdateEncoders();
	void RefreshSceneList();

private slots:
	void on_actionAddRoi_triggered();
	void on_actionRemoveRoi_triggered();
	void on_actionRoiUp_triggered();
	void on_actionRoiDown_triggered();

	void SceneSelectionChanged();
	void ItemSelected(QListWidgetItem *item, QListWidgetItem *);
	void PropertiesChanges();
	void UpdatePreview();

	/* Interactive preview handlers */
	void PreviewSelectRegion(const QString &id);
	void PreviewDeselectRegions();
	void PreviewRegionEdited(const QString &id, const QRect &canvasRect,
				 bool final);
	void PreviewCreateRegion(const QRect &canvasRect);
	void PreviewCenterEdited(const QString &id, const QPoint &canvasPos,
				 bool final);
	void PreviewRubberBandChanged(const QRect &canvasRect);

	void RefreshData();
	void RefreshSceneItems();

private:
	void AddRegionItem(int type);

	void RegionItemsToData();
	void RegionItemsFromData();

	std::vector<obs_encoder_roi> RegionsFromData(const std::string &uuid);
	void MoveRoiItem(Direction direction);
	void CreateDisplay(bool recreate = false);
	void ConnectPreviewSignals();
	void BuildOverlayRegions();
	void UpdateHistogram(uint32_t blockSize);
	RoiListItem *FindListItemById(const QString &id);

	/* Mask regions: quantized level grids cached per image path */
	struct MaskCache {
		QDateTime mtime;
		uint32_t blocks_w = 0, blocks_h = 0;
		std::vector<uint8_t> luma; /* one byte per block */
	};
	const MaskCache *GetMaskCache(const QString &path, uint32_t blocks_w,
				      uint32_t blocks_h);
	void UpdateMaskWatcher();

public:
	void ExpandMaskRegion(obs_data_t *data,
			      std::vector<obs_encoder_roi> &regions);

private:

	std::unordered_map<std::string, MaskCache> maskCache;
	QFileSystemWatcher maskWatcher;

	struct HotkeyCtx {
		RoiEditor *editor;
		std::string id;
	};
	void UnregisterRegionHotkey(const QString &id);
	std::unordered_map<std::string,
			   std::pair<obs_hotkey_pair_id,
				     std::unique_ptr<HotkeyCtx>>>
		hotkeyPairs;

	void closeEvent(QCloseEvent *event) override;

	static void SceneItemChanged(void *param, calldata_t *data);
	static void ItemRemovedOrAdded(void *param, calldata_t *data);
	static void DrawPreview(void *data, uint32_t cx, uint32_t cy);
	static void CreatePreviewTexture(RoiEditor *editor, uint32_t cx,
					 uint32_t cy);

	// All signals are added/cleared at once, so just store them in a vector somewhere
	std::vector<OBSSignal> sceneSignals;

	// key is scene UUID
	std::unordered_map<std::string, std::vector<OBSDataAutoRelease>>
		roi_data;

	bool enumerate_all_encoders = false;

	// Rendering stuff
	std::mutex preview_roi_mutex;
	std::vector<obs_encoder_roi> preview_roi;
	OBSWeakSourceAutoRelease previewSource;

	// Interactive overlay (outlines/handles), shared with the draw callback
	std::mutex overlay_mutex;
	std::vector<OverlayRegion> overlay_regions;
	QRect overlay_rubber;
	float overlay_dpr = 1.0f;

	bool debug_draw = false;
	bool debug_draw_single = false;
	bool rebuild_texture = false;
	bool texStepped = true;
	uint32_t texOpacity;
	uint32_t texBlockSize;

	gs_texrender_t *texRender = nullptr;
	gs_samplerstate_t *pointSampler = nullptr;
	gs_vertbuffer_t *rectFill = nullptr;

	// Qt stuff
	RoiListItem *currentItem = nullptr;
	QByteArray geometry;
};

enum ROIDataRoles { ROIData = Qt::UserRole };

extern RoiEditor *roi_edit;

/* Halt ROI and notify the user after an encoder error on an output. Safe to
 * call from any thread. Does nothing if no ROI is currently applied. */
void RoiHandleEncoderError(const char *output_name);

class RoiListItem : public QListWidgetItem {

public:
	enum RoiItemType {
		SceneItem = QListWidgetItem::UserType,
		Manual,
		CenterFocus,
		Mask,
	};

	RoiListItem(int type) : QListWidgetItem(nullptr, type) {}

	QVariant data(int role) const override;
	void setData(int role, const QVariant &value) override;

private:
	RoiData roi;
};

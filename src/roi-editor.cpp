#include "roi-editor.hpp"
#include "roi-tracker.hpp"
#include "roi-websocket.hpp"

#ifdef BUILD_STANDALONE
#include "external/display-helpers.hpp"
#include "external/qt-wrappers.hpp"
#else
#include "display-helpers.hpp"
#include "qt-wrappers.hpp"
#endif

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>
#include <graphics/matrix4.h>
#include <util/platform.h>
#include <util/profiler.hpp>

#include <QAction>
#include <QDesktopServices>
#include <QMessageBox>
#include <QPushButton>
#include <QUrl>
#include <QUrlQuery>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QMainWindow>
#include <QObject>
#include <QMenu>
#include <QTimer>
#include <QUuid>

using namespace std;

RoiEditor *roi_edit;

/// ToDo cleanup this whole refresh mess, just rebuild data always when necessary,
/// and then update preview if visible, always run encoder update.

RoiEditor::RoiEditor(QWidget *parent)
	: QDialog(parent),
	  ui(new Ui_ROIEditor),
	  geometry(QByteArray())
{
	ui->setupUi(this);

	setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);

	// Work around Qt not allowing this as a custom property
	setThemeID(ui->roiWarningLabel, "text-warning");
	setThemeID(ui->roiErrorLabel, "text-warning");

	// Hide properties until needed
	ui->roiPropertiesStack->setVisible(false);
	ui->roiCommonPropertiesGroupBox->setVisible(false);

	// Fill block size list
	ui->roiBlockSize->addItem(obs_module_text("ROI.BlockSize.16"), 16);
	ui->roiBlockSize->addItem(obs_module_text("ROI.BlockSize.32"), 32);
	ui->roiBlockSize->addItem(obs_module_text("ROI.BlockSize.64"), 64);
	ui->roiBlockSize->addItem(obs_module_text("ROI.BlockSize.128"), 128);

	// Fill smoothing options
	auto addSmoothingItem = [&](const char *text, int val) {
		ui->roiPropManualSmoothing->addItem(text, val);
		ui->roiPropSceneItemSmoothing->addItem(text, val);
	};

	addSmoothingItem(obs_module_text("ROI.Property.Smoothing.None"),
			 Smoothing::None);
	addSmoothingItem(obs_module_text("ROI.Property.Smoothing.Inside"),
			 Smoothing::Inside);
	addSmoothingItem(obs_module_text("ROI.Property.Smoothing.Outside"),
			 Smoothing::Outside);
	addSmoothingItem(obs_module_text("ROI.Property.Smoothing.Edge"),
			 Smoothing::Edge);

	connect(ui->close, &QPushButton::clicked, this, &RoiEditor::close);
	connect(ui->roiPropName, &QLineEdit::editingFinished, this,
		&RoiEditor::PropertiesChanges);
	/* Must be connected before UpdateEncoders: re-enabling ROI after the
	 * watchdog halted it resumes the tracker first. */
	connect(ui->enableRoi, &QCheckBox::checkStateChanged, this,
		[](Qt::CheckState state) {
			if (state == Qt::Checked)
				GetRoiTracker()->Resume();
		});
	connect(ui->enableRoi, &QCheckBox::checkStateChanged, this,
		&RoiEditor::UpdateEncoders);
	connect(ui->excludeRecordings, &QCheckBox::checkStateChanged, this,
		&RoiEditor::UpdateEncoders);
	connect(ui->amfLiveUpdates, &QCheckBox::checkStateChanged, this,
		&RoiEditor::UpdateEncoders);

	connect(ui->sceneSelect, &QComboBox::currentIndexChanged, this,
		&RoiEditor::SceneSelectionChanged);
	connect(ui->roiList, &QListWidget::currentItemChanged, this,
		&RoiEditor::ItemSelected);

	connect(ui->roiBlockSize, &QComboBox::currentIndexChanged, this,
		&RoiEditor::UpdatePreview);
	connect(ui->previewOpacity, &QSlider::valueChanged, this,
		&RoiEditor::UpdatePreview);
	connect(ui->previewStepped, &QCheckBox::checkStateChanged, this,
		&RoiEditor::UpdatePreview);

	connect(ui->roiPropPosX, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropPosY, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropSizeX, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropSizeY, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropPrioritySlider, &QSlider::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropSceneItem, &QComboBox::currentIndexChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropPinItem, &QComboBox::currentIndexChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropEnabled, &QCheckBox::checkStateChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropOuterPrioritySlider, &QSlider::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropStepsInnerSb, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropStepsOuterSb, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropRadiusInnerSb, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropRadiusInnerYSb, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropRadiusOuterSb, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropRadiusOuterYSb, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropRadiusInnerLock, &QToolButton::toggled, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropRadiusOuterLock, &QToolButton::toggled, this,
		&RoiEditor::PropertiesChanges);

	/* Locked radii keep X and Y in sync while editing */
	auto syncRadius = [this](QSpinBox *from, QSpinBox *to,
				 QToolButton *lock) {
		connect(from, &QSpinBox::valueChanged, this,
			[to, lock](int value) {
				if (!lock->isChecked())
					return;
				QSignalBlocker blocker(to);
				to->setValue(value);
			});
	};
	syncRadius(ui->roiPropRadiusInnerSb, ui->roiPropRadiusInnerYSb,
		   ui->roiPropRadiusInnerLock);
	syncRadius(ui->roiPropRadiusInnerYSb, ui->roiPropRadiusInnerSb,
		   ui->roiPropRadiusInnerLock);
	syncRadius(ui->roiPropRadiusOuterSb, ui->roiPropRadiusOuterYSb,
		   ui->roiPropRadiusOuterLock);
	syncRadius(ui->roiPropRadiusOuterYSb, ui->roiPropRadiusOuterSb,
		   ui->roiPropRadiusOuterLock);

	/* Mask region widgets */
	connect(ui->roiPropMaskPath, &QLineEdit::editingFinished, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropMaskBrowse, &QPushButton::clicked, this, [this]() {
		QString path = QFileDialog::getOpenFileName(
			this, obs_module_text("ROI.Property.Mask.Browse"),
			ui->roiPropMaskPath->text(),
			"Images (*.png *.jpg *.jpeg *.bmp *.webp)");
		if (path.isEmpty())
			return;
		ui->roiPropMaskPath->setText(path);
		PropertiesChanges();
	});

	/* Mask file auto-reload: re-apply when the image is overwritten so
	 * masks can be switched near-realtime by external tools */
	connect(&maskWatcher, &QFileSystemWatcher::fileChanged, this,
		[this](const QString &path) {
			maskCache.erase(path.toStdString());
			/* Debounce: writers often replace files in several
			 * steps, and the path may briefly not exist */
			QTimer::singleShot(200, this, [this]() {
				UpdateMaskWatcher();
				UpdatePreview();
				UpdateEncoders();
			});
		});
	connect(ui->roiPropManualSmoothingSteps, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropManualSmoothing, &QComboBox::currentIndexChanged,
		this, &RoiEditor::PropertiesChanges);
	connect(ui->roiPropManualSmoothingPriority, &QSlider::valueChanged,
		this, &RoiEditor::PropertiesChanges);
	connect(ui->roiPropCenterPosX, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropCenterPosY, &QSpinBox::valueChanged, this,
		&RoiEditor::PropertiesChanges);
	connect(ui->roiPropRadiusInnerCircle, &QCheckBox::checkStateChanged, this,
		&RoiEditor::PropertiesChanges);

	/* Keep the preview/histogram from resizing when the warning label
	 * toggles with the region count */
	{
		QSizePolicy sp = ui->roiWarningLabel->sizePolicy();
		sp.setRetainSizeWhenHidden(true);
		ui->roiWarningLabel->setSizePolicy(sp);
		ui->roiWarningLabel->setWordWrap(true);
	}

	connect(ui->regionSafetyCap, &QCheckBox::checkStateChanged, this,
		&RoiEditor::RefreshData);

	ConnectPreviewSignals();
}

void RoiEditor::ConnectPreviewSignals()
{
	connect(ui->preview, &RoiPreview::SelectRegion, this,
		&RoiEditor::PreviewSelectRegion);
	connect(ui->preview, &RoiPreview::DeselectRegions, this,
		&RoiEditor::PreviewDeselectRegions);
	connect(ui->preview, &RoiPreview::RegionEdited, this,
		&RoiEditor::PreviewRegionEdited);
	connect(ui->preview, &RoiPreview::CreateRegion, this,
		&RoiEditor::PreviewCreateRegion);
	connect(ui->preview, &RoiPreview::CenterEdited, this,
		&RoiEditor::PreviewCenterEdited);
	connect(ui->preview, &RoiPreview::RubberBandChanged, this,
		&RoiEditor::PreviewRubberBandChanged);
}

void RoiEditor::CreateDisplay(bool recreate)
{
	// Need to recreate the display because it cannot be reset from the destroyed state
	if (recreate && ui->preview->GetDisplay() == nullptr) {
		int idx = ui->previewLayout->indexOf(ui->preview);
		QSizePolicy policy = ui->preview->sizePolicy();
		QSize minimum = ui->preview->minimumSize();

		delete ui->preview;
		ui->preview = new RoiPreview(ui->layoutWidget_2);
		ui->preview->setObjectName("preview");
		ui->preview->setSizePolicy(policy);
		ui->preview->setMinimumSize(minimum);

		ui->previewLayout->insertWidget(idx, ui->preview);

		/* The widget is a fresh instance: all wiring must be redone */
		ConnectPreviewSignals();
	}

	/* Regions are edited in canvas space and mapped to the output
	 * resolution on apply; show an informational note when scaled. */
	obs_video_info ovi;
	obs_get_video_info(&ovi);
	const bool is_scaled = ovi.base_height != ovi.output_height ||
			       ovi.base_width != ovi.output_width;
	ui->roiErrorLabel->setVisible(is_scaled);

	auto addDrawCallback = [this]() {
		obs_display_add_draw_callback(ui->preview->GetDisplay(),
					      RoiEditor::DrawPreview, this);
	};
	connect(ui->preview, &OBSQTDisplay::DisplayCreated, addDrawCallback);
}

void RoiEditor::RefreshSceneList()
{
	QSignalBlocker sb(ui->sceneSelect);

	QVariant var = ui->sceneSelect->currentData();
	ui->sceneSelect->clear();

	obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);

	for (size_t idx = 0; idx < scenes.sources.num; idx++) {
		obs_source_t *src = scenes.sources.array[idx];
		ui->sceneSelect->addItem(obs_source_get_name(src),
					 obs_source_get_uuid(src));
	}

	obs_frontend_source_list_free(&scenes);

	if (!var.isValid()) {
		OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
		if (scene)
			var = QString(obs_source_get_uuid(scene));
	}

	int idx = ui->sceneSelect->findData(var);
	ui->sceneSelect->setCurrentIndex(idx);
}

struct SceneItemEnumCtx {
	QComboBox *combo;
	bool in_group = false;
};

static bool AddSceneItemToCombo(obs_scene_t *, obs_sceneitem_t *item,
				void *param)
{
	auto ctx = static_cast<SceneItemEnumCtx *>(param);

	QString name = QString::fromUtf8(
		obs_source_get_name(obs_sceneitem_get_source(item)));
	if (ctx->in_group)
		name.prepend(QStringLiteral("   "));

	ctx->combo->addItem(name, (qlonglong)obs_sceneitem_get_id(item));

	if (obs_sceneitem_is_group(item)) {
		ctx->in_group = true;
		obs_sceneitem_group_enum_items(item, AddSceneItemToCombo, ctx);
		ctx->in_group = false;
	}

	return true;
}

void RoiEditor::RefreshSceneItems()
{
	if (!ui->roiPropSceneItem->isVisible() &&
	    !ui->roiPropPinItem->isVisible())
		return;

	auto sceneVar = ui->sceneSelect->currentData();
	const string scene_uuid = sceneVar.toString().toStdString();
	OBSSourceAutoRelease source =
		obs_get_source_by_uuid(scene_uuid.c_str());

	if (!source)
		return;

	QSignalBlocker sb(ui->roiPropSceneItem);
	QSignalBlocker sb2(ui->roiPropPinItem);
	QVariant scene_item_id = ui->roiPropSceneItem->currentData();
	QVariant pin_item_id = ui->roiPropPinItem->currentData();

	ui->roiPropSceneItem->clear();
	ui->roiPropPinItem->clear();
	ui->roiPropPinItem->addItem(obs_module_text("ROI.Property.PinItem.None"),
				    (qlonglong)-1);

	SceneItemEnumCtx ctx;
	ctx.combo = ui->roiPropSceneItem;
	obs_scene_enum_items(obs_scene_from_source(source), AddSceneItemToCombo,
			     &ctx);

	SceneItemEnumCtx pinCtx;
	pinCtx.combo = ui->roiPropPinItem;
	obs_scene_enum_items(obs_scene_from_source(source), AddSceneItemToCombo,
			     &pinCtx);

	if (scene_item_id.isValid()) {
		int idx = ui->roiPropSceneItem->findData(
			scene_item_id.toLongLong());
		if (idx != -1)
			ui->roiPropSceneItem->setCurrentIndex(idx);
	}
	if (pin_item_id.isValid()) {
		int idx = ui->roiPropPinItem->findData(pin_item_id.toLongLong());
		ui->roiPropPinItem->setCurrentIndex(idx != -1 ? idx : 0);
	}
}

void RoiEditor::closeEvent(QCloseEvent *)
{
	geometry = saveGeometry();
	obs_frontend_save();

	// Clear some things we don't need while hidden
	QSignalBlocker sb(ui->roiList);
	ItemSelected(nullptr, nullptr);
	ui->roiList->clear();
}

/*
 * Slots
 */

void RoiEditor::SceneSelectionChanged()
{
	RegionItemsFromData();
	UpdatePreview();
}

void RoiEditor::RefreshData()
{
	RegionItemsToData();
	UpdateMaskWatcher();
	UpdatePreview();
	UpdateEncoders();
}

void RoiEditor::UpdateMaskWatcher()
{
	const QStringList old = maskWatcher.files();
	if (!old.isEmpty())
		maskWatcher.removePaths(old);

	QStringList paths;
	for (auto &scene : roi_data) {
		for (obs_data_t *data : scene.second) {
			if ((int)obs_data_get_int(data, "type") !=
			    RoiListItem::Mask)
				continue;
			const char *path =
				obs_data_get_string(data, "mask_path");
			if (path && *path && QFileInfo::exists(path))
				paths << QString::fromUtf8(path);
		}
	}

	paths.removeDuplicates();
	if (!paths.isEmpty())
		maskWatcher.addPaths(paths);
}

obs_data_array_t *RoiEditor::EnumRegionsData(const char *scene_uuid)
{
	obs_data_array_t *arr = obs_data_array_create();

	for (auto &scene : roi_data) {
		if (scene_uuid && scene.first != scene_uuid)
			continue;

		for (obs_data_t *data : scene.second) {
			OBSDataAutoRelease entry = obs_data_create();
			obs_data_set_string(entry, "id",
					    obs_data_get_string(data, "id"));
			obs_data_set_string(entry, "name",
					    obs_data_get_string(data, "name"));
			obs_data_set_int(entry, "type",
					 obs_data_get_int(data, "type"));
			obs_data_set_bool(entry, "enabled",
					  obs_data_get_bool(data, "enabled"));
			obs_data_set_string(entry, "scene_uuid",
					    scene.first.c_str());
			obs_data_array_push_back(arr, entry);
		}
	}

	return arr;
}

QString RoiEditor::FindRegionIdByName(const QString &name)
{
	QString found;
	const std::string nameStr = name.toStdString();

	for (auto &scene : roi_data) {
		for (obs_data_t *data : scene.second) {
			if (nameStr != obs_data_get_string(data, "name"))
				continue;
			if (!found.isEmpty())
				return QString(); /* ambiguous */
			found = obs_data_get_string(data, "id");
		}
	}

	return found;
}

bool RoiEditor::RoiGloballyEnabled() const
{
	return ui->enableRoi->isChecked();
}

size_t RoiEditor::TotalRegionCount() const
{
	size_t count = 0;
	for (const auto &scene : roi_data)
		count += scene.second.size();
	return count;
}

static QString RegionDisplayName(obs_data_t *data)
{
	const char *name = obs_data_get_string(data, "name");
	if (name && *name)
		return QString::fromUtf8(name);

	int type = (int)obs_data_get_int(data, "type");
	if (type == RoiListItem::Manual) {
		return QString(obs_module_text("ROI.Item.ManualRegion"))
			.arg(obs_data_get_int(data, "width"))
			.arg(obs_data_get_int(data, "height"))
			.arg(obs_data_get_int(data, "x"))
			.arg(obs_data_get_int(data, "y"));
	} else if (type == RoiListItem::SceneItem) {
		return QString(obs_module_text("ROI.Item.SceneItem"))
			.arg(obs_data_get_string(data, "scene_item_name"))
			.arg(obs_data_get_int(data, "scene_item_id"));
	} else if (type == RoiListItem::Mask) {
		return QString(obs_module_text("ROI.Item.Mask"))
			.arg(QFileInfo(QString::fromUtf8(obs_data_get_string(
					       data, "mask_path")))
				     .fileName());
	}
	return obs_module_text("ROI.Item.CenterFocus");
}

void RoiEditor::RegisterRegionHotkeys()
{
	for (auto &scene : roi_data) {
		for (obs_data_t *data : scene.second) {
			const char *id = obs_data_get_string(data, "id");
			if (!id || !*id || hotkeyPairs.count(id))
				continue;

			auto ctx = std::make_unique<HotkeyCtx>();
			ctx->editor = this;
			ctx->id = id;

			const QString display = RegionDisplayName(data);
			const QByteArray desc0 =
				QString(obs_module_text("ROI.Hotkey.Enable"))
					.arg(display)
					.toUtf8();
			const QByteArray desc1 =
				QString(obs_module_text("ROI.Hotkey.Disable"))
					.arg(display)
					.toUtf8();
			const std::string name0 = "roi_enable_" + ctx->id;
			const std::string name1 = "roi_disable_" + ctx->id;

			auto enableCb = [](void *param, obs_hotkey_pair_id,
					   obs_hotkey_t *,
					   bool pressed) -> bool {
				auto ctx = static_cast<HotkeyCtx *>(param);
				if (!pressed)
					return false;
				return ctx->editor->SetRegionEnabled(
					QString::fromStdString(ctx->id), true);
			};
			auto disableCb = [](void *param, obs_hotkey_pair_id,
					    obs_hotkey_t *,
					    bool pressed) -> bool {
				auto ctx = static_cast<HotkeyCtx *>(param);
				if (!pressed)
					return false;
				return ctx->editor->SetRegionEnabled(
					QString::fromStdString(ctx->id),
					false);
			};

			obs_hotkey_pair_id pair =
				obs_hotkey_pair_register_frontend(
					name0.c_str(), desc0.constData(),
					name1.c_str(), desc1.constData(),
					enableCb, disableCb, ctx.get(),
					ctx.get());
			if (pair == OBS_INVALID_HOTKEY_PAIR_ID)
				continue;

			/* Restore bindings persisted with the region */
			OBSDataArrayAutoRelease a0 =
				obs_data_get_array(data, "hotkey_enable");
			OBSDataArrayAutoRelease a1 =
				obs_data_get_array(data, "hotkey_disable");
			if (a0 || a1)
				obs_hotkey_pair_load(pair, a0, a1);

			/* Copy the key first: evaluation order of emplace
			 * arguments is unspecified and std::move(ctx) must
			 * not empty ctx before ctx->id is read */
			std::string key = ctx->id;
			hotkeyPairs.emplace(
				std::move(key),
				std::make_pair(pair, std::move(ctx)));
		}
	}
}

void RoiEditor::UnregisterRegionHotkey(const QString &id)
{
	auto it = hotkeyPairs.find(id.toStdString());
	if (it == hotkeyPairs.end())
		return;

	obs_hotkey_pair_unregister(it->second.first);
	hotkeyPairs.erase(it);
}

void RoiEditor::UnregisterRegionHotkeys()
{
	for (auto &pair : hotkeyPairs)
		obs_hotkey_pair_unregister(pair.second.first);
	hotkeyPairs.clear();
}

obs_data_t *RoiEditor::FindRegionById(const QString &id,
				      std::string *scene_uuid)
{
	if (id.isEmpty())
		return nullptr;

	const std::string idStr = id.toStdString();
	for (auto &scene : roi_data) {
		for (auto &roi : scene.second) {
			if (idStr == obs_data_get_string(roi, "id")) {
				if (scene_uuid)
					*scene_uuid = scene.first;
				return roi;
			}
		}
	}

	return nullptr;
}

bool RoiEditor::SetRegionEnabled(const QString &id, bool enabled)
{
	std::string scene_uuid;
	obs_data_t *roi = FindRegionById(id, &scene_uuid);
	if (!roi)
		return false;
	if (obs_data_get_bool(roi, "enabled") == enabled)
		return false;

	obs_data_set_bool(roi, "enabled", enabled);

	/* Sync the list item if the region's scene is currently displayed */
	auto var = ui->sceneSelect->currentData();
	if (var.isValid() && var.toString().toStdString() == scene_uuid) {
		int count = ui->roiList->count();
		for (int idx = 0; idx < count; idx++) {
			auto item = dynamic_cast<RoiListItem *>(
				ui->roiList->item(idx));
			if (!item)
				continue;

			RoiData data = item->data(ROIData).value<RoiData>();
			if (data.id != id)
				continue;

			data.enabled = enabled;
			item->setData(ROIData,
				      QVariant::fromValue<RoiData>(data));

			if (item == currentItem) {
				QSignalBlocker sb(ui->roiPropEnabled);
				ui->roiPropEnabled->setChecked(enabled);
			}
			break;
		}
	}

	UpdatePreview();
	UpdateEncoders();

	EmitRegionEnabledChanged(id.toUtf8().constData(), enabled);

	return true;
}

void RoiEditor::PropertiesChanges()
{
	auto item = currentItem;
	if (!item)
		return;

	/* Start from the existing data so identity fields (id, name, type,
	 * pinning) survive partial widget updates. */
	RoiData data = item->data(ROIData).value<RoiData>();
	const QString oldName = data.name;
	data.name = ui->roiPropName->text();
	data.priority = (float)ui->roiPropPrioritySlider->value() / 100.0f;
	data.enabled = ui->roiPropEnabled->isChecked();
	// ToDo link those to the other ones
	data.smoothing_steps = ui->roiPropManualSmoothingSteps->value();
	data.smoothing_type = ui->roiPropManualSmoothing->currentData().toInt();
	data.smoothing_priority =
		(float)ui->roiPropManualSmoothingPriority->value() / 100.0f;

	if (item->type() == RoiListItem::SceneItem) {
		data.scene_item_name = ui->roiPropSceneItem->currentText();
		data.scene_item_id =
			ui->roiPropSceneItem->currentData().toLongLong();
	} else if (item->type() == RoiListItem::Manual) {
		data.width = ui->roiPropSizeX->value();
		data.height = ui->roiPropSizeY->value();

		auto pinVar = ui->roiPropPinItem->currentData();
		const int64_t new_pin = pinVar.isValid() ? pinVar.toLongLong()
							 : -1;

		if (new_pin != data.pin_item_id) {
			/* Pin target changed: keep the region where it
			 * currently is on screen */
			auto sceneVar = ui->sceneSelect->currentData();
			OBSSourceAutoRelease src =
				sceneVar.isValid()
					? obs_get_source_by_uuid(
						  sceneVar.toString()
							  .toStdString()
							  .c_str())
					: nullptr;
			obs_scene_t *scn =
				src ? obs_scene_from_source(src) : nullptr;

			obs_encoder_roi aabb;
			int32_t abs_x, abs_y;
			if (data.pin_item_id >= 0 && scn &&
			    RoiResolveTrackedRect(scn, data.pin_item_id, 0.0f,
						  aabb)) {
				abs_x = (int32_t)aabb.left + data.pin_offset_x;
				abs_y = (int32_t)aabb.top + data.pin_offset_y;
			} else {
				abs_x = (int32_t)data.posX;
				abs_y = (int32_t)data.posY;
			}

			if (new_pin >= 0 && scn &&
			    RoiResolveTrackedRect(scn, new_pin, 0.0f, aabb)) {
				data.pin_offset_x =
					abs_x - (int32_t)aabb.left;
				data.pin_offset_y = abs_y - (int32_t)aabb.top;
			} else if (new_pin >= 0) {
				data.pin_offset_x = 0;
				data.pin_offset_y = 0;
			} else {
				data.posX = (uint32_t)std::max(abs_x, 0);
				data.posY = (uint32_t)std::max(abs_y, 0);
			}
			data.pin_item_id = new_pin;

			/* Retarget position spinboxes to the new semantics;
			 * currentItem is nulled so setValue doesn't recurse */
			auto prev = currentItem;
			currentItem = nullptr;
			const bool pinned = new_pin >= 0;
			ui->roiPropPosX->setMinimum(pinned ? -16384 : 0);
			ui->roiPropPosY->setMinimum(pinned ? -16384 : 0);
			ui->roiPropPosX->setValue(pinned ? data.pin_offset_x
							 : (int)data.posX);
			ui->roiPropPosY->setValue(pinned ? data.pin_offset_y
							 : (int)data.posY);
			currentItem = prev;
		} else if (data.pin_item_id >= 0) {
			data.pin_offset_x = ui->roiPropPosX->value();
			data.pin_offset_y = ui->roiPropPosY->value();
		} else {
			data.posX = ui->roiPropPosX->value();
			data.posY = ui->roiPropPosY->value();
		}
	} else if (item->type() == RoiListItem::CenterFocus) {
		data.inner_radius_x = ui->roiPropRadiusInnerSb->value();
		data.inner_radius_y = ui->roiPropRadiusInnerYSb->value();
		data.inner_lock = ui->roiPropRadiusInnerLock->isChecked();
		data.outer_radius_x = ui->roiPropRadiusOuterSb->value();
		data.outer_radius_y = ui->roiPropRadiusOuterYSb->value();
		data.outer_lock = ui->roiPropRadiusOuterLock->isChecked();
		data.inner_circle = ui->roiPropRadiusInnerCircle->isChecked();
		data.inner_steps = ui->roiPropStepsInnerSb->value();
		data.outer_steps = ui->roiPropStepsOuterSb->value();
		data.outer_priority =
			(float)ui->roiPropOuterPrioritySlider->value() / 100.0f;
		data.center_x = ui->roiPropCenterPosX->value();
		data.center_y = ui->roiPropCenterPosY->value();
	} else if (item->type() == RoiListItem::Mask) {
		data.mask_path = ui->roiPropMaskPath->text();
	}

	item->setData(ROIData, QVariant::fromValue<RoiData>(data));

	/* Keep hotkey descriptions in sync with the region name */
	if (oldName != data.name) {
		auto it = hotkeyPairs.find(data.id.toStdString());
		if (it != hotkeyPairs.end()) {
			const QString display =
				data.name.isEmpty()
					? QStringLiteral("?")
					: data.name;
			const QByteArray desc0 =
				QString(obs_module_text("ROI.Hotkey.Enable"))
					.arg(display)
					.toUtf8();
			const QByteArray desc1 =
				QString(obs_module_text("ROI.Hotkey.Disable"))
					.arg(display)
					.toUtf8();
			obs_hotkey_pair_set_descriptions(it->second.first,
							 desc0.constData(),
							 desc1.constData());
		}
	}

	RefreshData();
}

void RoiEditor::ItemSelected(QListWidgetItem *item, QListWidgetItem *)
{
	currentItem = nullptr;

	auto new_item = dynamic_cast<RoiListItem *>(item);
	if (!new_item) {
		ui->roiCommonPropertiesGroupBox->setVisible(false);
		ui->roiPropertiesStack->setVisible(false);
		return;
	}

	ui->roiCommonPropertiesGroupBox->setVisible(true);
	ui->roiPropertiesStack->setVisible(true);

	QVariant var = item->data(ROIData);
	RoiData data = var.value<RoiData>();

	// Generic properties
	ui->roiPropName->setText(data.name);
	ui->roiPropEnabled->setChecked(data.enabled);
	ui->roiPropPrioritySlider->setValue((int)(100 * data.priority));

	// The "Manual" widgets act as a master for all other ones for the same values
	ui->roiPropManualSmoothingPriority->setValue(
		(int)(100 * data.smoothing_priority));
	ui->roiPropManualSmoothingSteps->setValue(data.smoothing_steps);

	int idx = ui->roiPropManualSmoothing->findData(data.smoothing_type);
	if (idx != -1)
		ui->roiPropManualSmoothing->setCurrentIndex(idx);

	// Type specific properties
	if (item->type() == RoiListItem::SceneItem) {
		ui->roiPropertiesStack->setCurrentWidget(
			ui->roiSceneItemPropertiesGroupBox);

		RefreshSceneItems();
		int idx = ui->roiPropSceneItem->findData(data.scene_item_id);
		if (idx != -1)
			ui->roiPropSceneItem->setCurrentIndex(idx);

	} else if (item->type() == RoiListItem::Manual) {
		ui->roiPropertiesStack->setCurrentWidget(
			ui->roiManualPropertiesGroupBox);

		RefreshSceneItems();

		const bool pinned = data.pin_item_id >= 0;
		int pinIdx = ui->roiPropPinItem->findData(
			(qlonglong)data.pin_item_id);
		ui->roiPropPinItem->setCurrentIndex(pinIdx != -1 ? pinIdx : 0);

		/* When pinned, the position spinboxes edit the offset from
		 * the pinned item (may be negative) */
		ui->roiPropPosX->setMinimum(pinned ? -16384 : 0);
		ui->roiPropPosY->setMinimum(pinned ? -16384 : 0);
		ui->roiPropPosX->setValue(pinned ? data.pin_offset_x
						 : (int)data.posX);
		ui->roiPropPosY->setValue(pinned ? data.pin_offset_y
						 : (int)data.posY);
		ui->roiPropSizeX->setValue(data.width);
		ui->roiPropSizeY->setValue(data.height);

	} else if (item->type() == RoiListItem::CenterFocus) {
		ui->roiPropertiesStack->setCurrentWidget(
			ui->roiCenterFocusPropertiesGroupBox);

		ui->roiPropOuterPrioritySlider->setValue(
			(int)(100 * data.outer_priority));
		ui->roiPropRadiusInnerLock->setChecked(data.inner_lock);
		ui->roiPropRadiusOuterLock->setChecked(data.outer_lock);
		{
			/* Block the lock-sync lambdas while populating */
			QSignalBlocker b1(ui->roiPropRadiusInnerSb);
			QSignalBlocker b2(ui->roiPropRadiusInnerYSb);
			QSignalBlocker b3(ui->roiPropRadiusOuterSb);
			QSignalBlocker b4(ui->roiPropRadiusOuterYSb);
			ui->roiPropRadiusInnerSb->setValue(
				data.inner_radius_x);
			ui->roiPropRadiusInnerYSb->setValue(
				data.inner_radius_y);
			ui->roiPropRadiusOuterSb->setValue(
				data.outer_radius_x);
			ui->roiPropRadiusOuterYSb->setValue(
				data.outer_radius_y);
		}
		ui->roiPropRadiusInnerCircle->setChecked(data.inner_circle);
		ui->roiPropStepsInnerSb->setValue(data.inner_steps);
		ui->roiPropStepsOuterSb->setValue(data.outer_steps);
		ui->roiPropCenterPosX->setValue(data.center_x);
		ui->roiPropCenterPosY->setValue(data.center_y);
	} else if (item->type() == RoiListItem::Mask) {
		ui->roiPropertiesStack->setCurrentWidget(
			ui->roiMaskPropertiesGroupBox);

		ui->roiPropMaskPath->setText(data.mask_path);
	}

	/* Only set after loading so any signals to PropertiesChanged are no-ops */
	currentItem = new_item;

	/* Refresh selection highlight on the interactive preview */
	UpdatePreview();
}

void RoiEditor::UpdatePreview()
{
	if (!isVisible())
		return;

	const uint32_t blockSize = ui->roiBlockSize->currentData().toInt();
	if (!blockSize)
		return;

	auto var = ui->sceneSelect->currentData();
	if (!var.isValid())
		return;

	const string scene_uuid = var.toString().toStdString();

	preview_roi_mutex.lock();
	preview_roi = RegionsFromData(scene_uuid);
	preview_roi_mutex.unlock();

	QString usage = QString("%1 %2")
				.arg(obs_module_text("ROI.Usage"))
				.arg(preview_roi.size());
	const size_t cap = ui->regionSafetyCap->isChecked() ? 250 : 256;
	ui->roiWarningLabel->setVisible(preview_roi.size() > cap);
	ui->roiUsageLabel->setText(usage);

	OBSSourceAutoRelease program = obs_frontend_get_current_scene();
	const char *program_uuid = obs_source_get_uuid(program);

	if (scene_uuid != program_uuid) {
		OBSSourceAutoRelease selected =
			obs_get_source_by_uuid(scene_uuid.c_str());
		previewSource = obs_source_get_weak_source(selected);
	} else {
		previewSource = nullptr;
	}

	texBlockSize = blockSize;
	texOpacity = ui->previewOpacity->value();
	texStepped = ui->previewStepped->isChecked();

	BuildOverlayRegions();
	UpdateHistogram(blockSize);

	rebuild_texture = true;
}

/* Count screen blocks per priority bucket, mirroring the heatmap texture
 * exactly: same block grid, same rect rounding, same painter order
 * (reverse, so the earliest region in the list wins overlaps). */
void RoiEditor::UpdateHistogram(uint32_t blockSize)
{
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	if (!ovi.base_width || !ovi.base_height || !blockSize)
		return;

	const uint32_t blocks_w = (ovi.base_width + blockSize - 1) / blockSize;
	const uint32_t blocks_h =
		(ovi.base_height + blockSize - 1) / blockSize;

	std::vector<int8_t> grid((size_t)blocks_w * blocks_h,
				 (int8_t)kRoiBucketNeutral);

	for (auto it = preview_roi.rbegin(); it != preview_roi.rend(); ++it) {
		const obs_encoder_roi &roi = *it;
		/* Normalize defensively: an inverted rect (left > right)
		 * would make std::fill run past the buffer end */
		const uint32_t roi_left = std::min(roi.left, roi.right);
		const uint32_t roi_right = std::max(roi.left, roi.right);
		const uint32_t roi_top = std::min(roi.top, roi.bottom);
		const uint32_t roi_bottom = std::max(roi.top, roi.bottom);

		const uint32_t left = std::min(roi_left / blockSize, blocks_w);
		const uint32_t top = std::min(roi_top / blockSize, blocks_h);
		const uint32_t right = std::min(
			(roi_right + blockSize - 1) / blockSize, blocks_w);
		const uint32_t bottom = std::min(
			(roi_bottom + blockSize - 1) / blockSize, blocks_h);

		if (left >= right || top >= bottom)
			continue;

		const int8_t bucket = (int8_t)RoiPriorityBucket(roi.priority);

		for (uint32_t y = top; y < bottom; y++) {
			int8_t *row = grid.data() + (size_t)y * blocks_w;
			std::fill(row + left, row + right, bucket);
		}
	}

	std::array<uint32_t, kRoiBucketCount> counts = {};
	for (int8_t bucket : grid)
		counts[bucket]++;

	ui->roiHistogram->SetData(counts, blockSize);
}

/*
 * Region<->Data Conversions
 */

void RoiEditor::RegionItemsFromData()
{
	auto var = ui->sceneSelect->currentData();
	if (!var.isValid())
		return;

	ui->roiList->clear();

	const string scene_uuid = var.toString().toStdString();
	for (obs_data_t *roi : roi_data[scene_uuid]) {
		int type = obs_data_get_int(roi, "type");
		RoiData data = RoiData::fromObsData(roi);

		RoiListItem *item = new RoiListItem(type);
		item->setData(ROIData, QVariant::fromValue<RoiData>(data));

		ui->roiList->addItem(item);
	}
}

void RoiEditor::RegionItemsToData()
{
	auto var = ui->sceneSelect->currentData();
	if (!var.isValid())
		return;

	const string scene_uuid = var.toString().toStdString();
	roi_data[scene_uuid].clear();

	int count = ui->roiList->count();
	for (int idx = 0; idx < count; idx++) {
		auto item = dynamic_cast<RoiListItem *>(ui->roiList->item(idx));
		if (!item)
			continue;

		auto var = item->data(ROIData);
		auto roi = var.value<RoiData>();

		/* Regions created before ids existed get one on first save */
		if (roi.id.isEmpty()) {
			roi.id = QUuid::createUuid().toString(
				QUuid::WithoutBraces);
			item->setData(ROIData, QVariant::fromValue<RoiData>(roi));
		}

		obs_data_t *data = obs_data_create();
		obs_data_set_string(data, "id", roi.id.toUtf8().constData());
		obs_data_set_string(data, "name", roi.name.toUtf8().constData());
		obs_data_set_double(data, "priority", roi.priority);
		obs_data_set_bool(data, "enabled", roi.enabled);
		obs_data_set_int(data, "type", item->type());

		if (item->type() == RoiListItem::SceneItem) {
			obs_data_set_int(data, "scene_item_id",
					 roi.scene_item_id);
			obs_data_set_string(
				data, "scene_item_name",
				roi.scene_item_name.toUtf8().constData());
			obs_data_set_int(data, "smoothing_steps",
					 roi.smoothing_steps);
			obs_data_set_int(data, "smoothing_type",
					 roi.smoothing_type);
			obs_data_set_double(data, "smoothing_priority",
					    roi.smoothing_priority);
		} else if (item->type() == RoiListItem::Manual) {
			obs_data_set_int(data, "x", roi.posX);
			obs_data_set_int(data, "y", roi.posY);
			obs_data_set_int(data, "width", roi.width);
			obs_data_set_int(data, "height", roi.height);
			if (roi.pin_item_id >= 0) {
				obs_data_set_int(data, "pin_item_id",
						 roi.pin_item_id);
				obs_data_set_int(data, "pin_offset_x",
						 roi.pin_offset_x);
				obs_data_set_int(data, "pin_offset_y",
						 roi.pin_offset_y);
			}
			obs_data_set_int(data, "smoothing_steps",
					 roi.smoothing_steps);
			obs_data_set_double(data, "smoothing_priority",
					    roi.smoothing_priority);
			obs_data_set_int(data, "smoothing_type",
					 roi.smoothing_type);
		} else if (item->type() == RoiListItem::CenterFocus) {
			obs_data_set_int(data, "center_radius_inner_x",
					 roi.inner_radius_x);
			obs_data_set_int(data, "center_radius_inner_y",
					 roi.inner_radius_y);
			obs_data_set_int(data, "center_radius_outer_x",
					 roi.outer_radius_x);
			obs_data_set_int(data, "center_radius_outer_y",
					 roi.outer_radius_y);
			obs_data_set_bool(data, "center_lock_inner",
					  roi.inner_lock);
			obs_data_set_bool(data, "center_lock_outer",
					  roi.outer_lock);
			obs_data_set_bool(data, "center_circle",
					  roi.inner_circle);
			obs_data_set_int(data, "center_steps_inner",
					 roi.inner_steps);
			obs_data_set_int(data, "center_steps_outer",
					 roi.outer_steps);
			obs_data_set_double(data, "center_priority_outer",
					    roi.outer_priority);
			obs_data_set_int(data, "center_x", roi.center_x);
			obs_data_set_int(data, "center_y", roi.center_y);
		} else if (item->type() == RoiListItem::Mask) {
			obs_data_set_string(
				data, "mask_path",
				roi.mask_path.toUtf8().constData());
		}

		roi_data[scene_uuid].emplace_back(data);
	}
}

static constexpr int32_t kMinBlockSize = 16; // Use H.264 as a baseline

/* radius is the Y radius; x_scale stretches the X radius relative to it
 * (radius_x = radius * x_scale) for both the rectangular and elliptical
 * shapes. */
static void BuildInnerRegions(vector<obs_encoder_roi> &rois, float priority,
			      int64_t steps, int64_t radius, double x_scale,
			      int32_t center_x, int32_t center_y,
			      bool circle_inner, uint32_t width,
			      uint32_t height)
{
	if (!radius || height < radius ||
	    width < (int64_t)((double)radius * x_scale) ||
	    radius < kMinBlockSize / 2 || x_scale <= 0.0 || priority == 0.0 ||
	    !steps)
		return;
	int32_t interval = radius / steps;

	if (interval < kMinBlockSize) {
		/* Clamp interval size and step count to the smallest block size */
		interval = kMinBlockSize;
		steps = std::max(radius / interval, 1LL);
	} else if (interval % kMinBlockSize) {
		/* Round interval to nearest multiple of kMinBlockSize */
		interval =
			(int32_t)round((float)interval / float(kMinBlockSize)) *
			kMinBlockSize;
		steps = std::max((radius + kMinBlockSize) / interval, 1LL);
	}

	double priority_interval = priority / (double)steps;
	const double aspect = x_scale;

	int32_t middle_x = center_x >= 0 ? center_x : width / 2;
	int32_t middle_y = center_y >= 0 ? center_y : height / 2;

	if (!circle_inner) {
		for (int32_t i = 1; i <= steps; i++) {
			// Configurable center point means we have to clamp these.
			uint32_t top =
				std::clamp(middle_y - interval * i, 0, 16384);
			uint32_t bottom =
				std::clamp(middle_y + interval * i, 0, 16384);
			uint32_t left = std::clamp(
				(int32_t)(middle_x - interval * i * aspect), 0,
				16384);
			uint32_t right = std::clamp(
				(int32_t)(middle_x + interval * i * aspect), 0,
				16384);
			float region_priority =
				(float)(priority - priority_interval * (i - 1));

			obs_encoder_roi roi = {top, bottom, left, right,
					       region_priority};
			rois.push_back(roi);
		}
	} else {
		// Circular region, extremely inefficient.
		for (int32_t i = 1; i <= steps; i++) {
			float region_priority =
				(float)(priority - priority_interval * (i - 1));

			int32_t radius = interval * i;
			int32_t x_off = kMinBlockSize / 2;
			int32_t prev_y_off = 0;

			while (x_off < radius) {
				int32_t y_off =
					sqrt(pow(radius, 2) - pow(x_off, 2));
				if (y_off <= 0)
					break;

				// Avoid overlapping/duplicate regions
				if (y_off != prev_y_off) {
					/* Clamp like the non-circle branch:
					 * an off-center circle can extend past
					 * the canvas edges and the unsigned
					 * cast would wrap around. */
					obs_encoder_roi roi = {
						(uint32_t)std::clamp(
							middle_y - y_off, 0,
							16384),
						(uint32_t)std::clamp(
							middle_y + y_off, 0,
							16384),
						(uint32_t)std::clamp(
							(int32_t)(middle_x -
								  x_off *
									  aspect),
							0, 16384),
						(uint32_t)std::clamp(
							(int32_t)(middle_x +
								  x_off *
									  aspect),
							0, 16384),
						region_priority};
					rois.push_back(roi);
					prev_y_off = y_off;
				}

				x_off += kMinBlockSize / 2;
			}
		}
	}
}

/* radius is the Y radius; x_scale stretches the X radius relative to it. */
static void BuildOuterRegions(vector<obs_encoder_roi> &rois, float priority,
			      int64_t steps, int64_t radius, double x_scale,
			      uint32_t width, uint32_t height)
{
	if (!radius || height / 2 < radius ||
	    width / 2 < (int64_t)((double)radius * x_scale) ||
	    radius < kMinBlockSize || x_scale <= 0.0 || priority == 0.0 ||
	    !steps)
		return;

	int64_t interval = radius / steps;

	if (interval < kMinBlockSize) {
		/* Clamp interval size and step count to the smallest block size */
		interval = kMinBlockSize;
		steps = std::max(radius / interval, 1LL);
	} else if (interval % kMinBlockSize) {
		/* Round interval to nearest multiple of kMinBlockSize */
		interval =
			(int64_t)round((float)interval / float(kMinBlockSize)) *
			kMinBlockSize;
		steps = std::max((radius + kMinBlockSize) / interval, 1LL);
	}

	double priority_interval = priority / (double)steps;
	const double aspect = x_scale;

	/* Add neutral baseline */
	obs_encoder_roi neutral = {(uint32_t)radius,
				   (uint32_t)(height - radius),
				   (uint32_t)((double)radius * aspect),
				   (uint32_t)(width - (double)radius * aspect),
				   0.0f};
	rois.push_back(neutral);

	for (int i = 1; steps > 1 && i < steps; i++) {
		obs_encoder_roi roi = {
			(uint32_t)(radius - interval * i),
			(uint32_t)(height - radius + interval * i),
			(uint32_t)((double)(radius - interval * i) * aspect),
			(uint32_t)(width -
				   (double)(radius - interval * i) * aspect),
			(float)(priority_interval * i)};
		rois.push_back(roi);
	}

	/* Ensure last region always goes to frame edges */
	obs_encoder_roi final = {0, height, 0, width, (float)priority};
	rois.push_back(final);
}

static void BuildCenterFocusROI(vector<obs_encoder_roi> &rois, obs_data_t *data,
				uint32_t width, uint32_t height)
{
	int64_t inner_rx = obs_data_get_int(data, "center_radius_inner_x");
	int64_t inner_ry = obs_data_get_int(data, "center_radius_inner_y");
	bool circle_inner = obs_data_get_bool(data, "center_circle");
	int64_t outer_rx = obs_data_get_int(data, "center_radius_outer_x");
	int64_t outer_ry = obs_data_get_int(data, "center_radius_outer_y");
	int64_t steps_inner = obs_data_get_int(data, "center_steps_inner");
	int64_t steps_outer = obs_data_get_int(data, "center_steps_outer");
	int32_t center_x = obs_data_get_int(data, "center_x");
	int32_t center_y = obs_data_get_int(data, "center_y");
	double priority_outer =
		obs_data_get_double(data, "center_priority_outer");
	double priority = obs_data_get_double(data, "priority");

	const double inner_scale =
		inner_ry > 0 ? (double)inner_rx / (double)inner_ry : 0.0;
	const double outer_scale =
		outer_ry > 0 ? (double)outer_rx / (double)outer_ry : 0.0;

	/* Inner regions (if any) */
	BuildInnerRegions(rois, priority, steps_inner, inner_ry, inner_scale,
			  center_x, center_y, circle_inner, width, height);
	BuildOuterRegions(rois, priority_outer, steps_outer, outer_ry,
			  outer_scale, width, height);
}

/*
 * Mask regions
 */

const RoiEditor::MaskCache *RoiEditor::GetMaskCache(const QString &path,
						    uint32_t blocks_w,
						    uint32_t blocks_h)
{
	if (path.isEmpty())
		return nullptr;

	const std::string key = path.toStdString();

	QFileInfo info(path);
	if (!info.exists()) {
		maskCache.erase(key);
		return nullptr;
	}

	auto it = maskCache.find(key);
	if (it != maskCache.end() && it->second.mtime == info.lastModified() &&
	    it->second.blocks_w == blocks_w && it->second.blocks_h == blocks_h)
		return &it->second;

	QImage img(path);
	if (img.isNull()) {
		maskCache.erase(key);
		return nullptr;
	}

	img = img.convertToFormat(QImage::Format_Grayscale8)
		      .scaled(blocks_w, blocks_h, Qt::IgnoreAspectRatio,
			      Qt::SmoothTransformation);

	MaskCache cache;
	cache.mtime = info.lastModified();
	cache.blocks_w = blocks_w;
	cache.blocks_h = blocks_h;
	cache.luma.resize((size_t)blocks_w * blocks_h);
	for (uint32_t y = 0; y < blocks_h; y++) {
		memcpy(cache.luma.data() + (size_t)y * blocks_w,
		       img.constScanLine(y), blocks_w);
	}

	auto res = maskCache.insert_or_assign(key, std::move(cache));
	return &res.first->second;
}

/* Turn a grayscale mask image into ROI rects: luminance scales the region's
 * priority per 16px block, quantized to 25% steps (the histogram buckets) so
 * neighbouring blocks merge into few rects. Greedy decomposition: horizontal
 * runs of equal level, merged with the identical run in the row above. */
void RoiEditor::ExpandMaskRegion(obs_data_t *data,
				 std::vector<obs_encoder_roi> &regions)
{
	const float priority = (float)obs_data_get_double(data, "priority");
	if (priority == 0.0f)
		return;

	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	if (!ovi.base_width || !ovi.base_height)
		return;

	const uint32_t bw =
		(ovi.base_width + kMinBlockSize - 1) / kMinBlockSize;
	const uint32_t bh =
		(ovi.base_height + kMinBlockSize - 1) / kMinBlockSize;

	const MaskCache *mask = GetMaskCache(
		QString::fromUtf8(obs_data_get_string(data, "mask_path")), bw,
		bh);
	if (!mask)
		return;

	std::vector<int8_t> level((size_t)bw * bh);
	for (size_t i = 0; i < level.size(); i++) {
		const float p = priority * (float)mask->luma[i] / 255.0f;
		level[i] = (int8_t)std::lround(p / 0.25f); /* -4..4 */
	}

	struct OpenRect {
		uint32_t left, right, top;
		int8_t lv;
	};
	std::vector<OpenRect> open, next;

	auto flush = [&](const OpenRect &rect, uint32_t bottom_row) {
		regions.push_back({rect.top * kMinBlockSize,
				   bottom_row * kMinBlockSize,
				   rect.left * kMinBlockSize,
				   rect.right * kMinBlockSize,
				   (float)rect.lv * 0.25f});
	};

	for (uint32_t y = 0; y <= bh; y++) {
		next.clear();

		if (y < bh) {
			const int8_t *row = level.data() + (size_t)y * bw;
			uint32_t x = 0;
			while (x < bw) {
				if (!row[x]) {
					x++;
					continue;
				}
				const uint32_t start = x;
				const int8_t lv = row[x];
				while (x < bw && row[x] == lv)
					x++;
				next.push_back({start, x, y, lv});
			}
		}

		for (const OpenRect &o : open) {
			bool merged = false;
			for (OpenRect &n : next) {
				if (n.top == y && n.left == o.left &&
				    n.right == o.right && n.lv == o.lv) {
					n.top = o.top; /* extend downwards */
					merged = true;
					break;
				}
			}
			if (!merged)
				flush(o, y);
		}

		open = next;
	}
}

/* True for region types that must be re-evaluated against the live scene
 * every frame (Scene Item regions, and Manual regions pinned to an item) */
static bool RegionIsTracked(obs_data_t *data)
{
	auto type = static_cast<RoiListItem::RoiItemType>(
		obs_data_get_int(data, "type"));

	if (type == RoiListItem::SceneItem)
		return true;

	return type == RoiListItem::Manual &&
	       obs_data_has_user_value(data, "pin_item_id");
}

/// Expand a non-tracked (Manual fixed / Center Focus) region into rects
static void ExpandStaticRegion(obs_data_t *data, obs_source_t *source,
			       vector<obs_encoder_roi> &regions)
{
	float priority = obs_data_get_double(data, "priority");
	auto type = static_cast<RoiListItem::RoiItemType>(
		obs_data_get_int(data, "type"));

	if (type == RoiListItem::Manual) {
		uint32_t left = (uint32_t)obs_data_get_int(data, "x");
		uint32_t top = (uint32_t)obs_data_get_int(data, "y");
		uint32_t right =
			left + (uint32_t)obs_data_get_int(data, "width");
		uint32_t bottom =
			top + (uint32_t)obs_data_get_int(data, "height");

		// Invalid ROI
		if (right == 0 || bottom == 0)
			return;

		obs_encoder_roi roi{top, bottom, left, right, priority};

		int smoothing_type = obs_data_get_int(data, "smoothing_type");
		int smoothing_steps =
			obs_data_get_int(data, "smoothing_steps");
		double smoothing_priority =
			obs_data_get_double(data, "smoothing_priority");

		if (smoothing_type != kRoiSmoothingNone &&
		    smoothing_steps > 1 && smoothing_priority != priority) {
			RoiSmoothExpand(regions, roi, smoothing_type,
					smoothing_steps, smoothing_priority);
		} else {
			regions.push_back(roi);
		}

	} else if (type == RoiListItem::CenterFocus) {
		uint32_t cx = obs_source_get_width(source);
		uint32_t cy = obs_source_get_height(source);
		BuildCenterFocusROI(regions, data, cx, cy);
	} else if (type == RoiListItem::Mask) {
		roi_edit->ExpandMaskRegion(data, regions);
	}
}

/// Create actual obs_encoder_roi structs from configured regions
vector<obs_encoder_roi> RoiEditor::RegionsFromData(const string &uuid)
{
	const auto &region_data = roi_data[uuid];
	if (region_data.empty())
		return {};
	OBSSourceAutoRelease source = obs_get_source_by_uuid(uuid.c_str());
	if (!source)
		return {};

	vector<obs_encoder_roi> regions;

	for (obs_data_t *data : region_data) {
		if (!obs_data_get_bool(data, "enabled"))
			continue;

		if (!RegionIsTracked(data)) {
			ExpandStaticRegion(data, source, regions);
			continue;
		}

		float priority = obs_data_get_double(data, "priority");
		auto type = static_cast<RoiListItem::RoiItemType>(
			obs_data_get_int(data, "type"));
		int smoothing_type = obs_data_get_int(data, "smoothing_type");
		int smoothing_steps =
			obs_data_get_int(data, "smoothing_steps");
		double smoothing_priority =
			obs_data_get_double(data, "smoothing_priority");

		obs_encoder_roi roi;
		bool valid;

		if (type == RoiListItem::SceneItem) {
			valid = RoiResolveTrackedRect(
				obs_scene_from_source(source),
				obs_data_get_int(data, "scene_item_id"),
				priority, roi);
		} else {
			/* Manual pinned to a scene item */
			valid = RoiResolvePinnedRect(
				obs_scene_from_source(source),
				obs_data_get_int(data, "pin_item_id"),
				(int32_t)obs_data_get_int(data,
							  "pin_offset_x"),
				(int32_t)obs_data_get_int(data,
							  "pin_offset_y"),
				(uint32_t)obs_data_get_int(data, "width"),
				(uint32_t)obs_data_get_int(data, "height"),
				priority, roi);
		}

		if (!valid)
			continue;

		if (smoothing_type != kRoiSmoothingNone &&
		    smoothing_steps > 1 && smoothing_priority != priority) {
			RoiSmoothExpand(regions, roi, smoothing_type,
					smoothing_steps, smoothing_priority);
		} else {
			regions.push_back(roi);
		}
	}

	return regions;
}

/*
 * Interactive preview
 */

void RoiEditor::BuildOverlayRegions()
{
	std::vector<OverlayRegion> regions;

	auto var = ui->sceneSelect->currentData();
	if (var.isValid()) {
		const string scene_uuid = var.toString().toStdString();
		OBSSourceAutoRelease source =
			obs_get_source_by_uuid(scene_uuid.c_str());

		obs_video_info ovi = {};
		obs_get_video_info(&ovi);

		auto current = ui->roiList->currentItem();
		int count = ui->roiList->count();

		for (int idx = 0; idx < count; idx++) {
			auto item = dynamic_cast<RoiListItem *>(
				ui->roiList->item(idx));
			if (!item)
				continue;

			RoiData data = item->data(ROIData).value<RoiData>();

			OverlayRegion region;
			region.id = data.id;
			region.type = item->type();
			region.selected = (item == current);

			if (item->type() == RoiListItem::Manual) {
				if (data.pin_item_id >= 0) {
					/* Pinned: live position, not editable
					 * by dragging */
					obs_encoder_roi roi;
					if (source &&
					    RoiResolvePinnedRect(
						    obs_scene_from_source(
							    source),
						    data.pin_item_id,
						    data.pin_offset_x,
						    data.pin_offset_y,
						    data.width, data.height,
						    0.0f, roi)) {
						region.rect = QRectF(
							QPointF(roi.left,
								roi.top),
							QPointF(roi.right,
								roi.bottom));
					}
				} else {
					region.rect =
						QRectF(data.posX, data.posY,
						       data.width,
						       data.height);
					region.movable = true;
				}
			} else if (item->type() == RoiListItem::SceneItem) {
				obs_encoder_roi roi;
				if (source &&
				    RoiResolveTrackedRect(
					    obs_scene_from_source(source),
					    data.scene_item_id, 0.0f, roi)) {
					region.rect = QRectF(
						QPointF(roi.left, roi.top),
						QPointF(roi.right,
							roi.bottom));
				}
			} else if (item->type() == RoiListItem::CenterFocus) {
				region.hasCenter = true;
				qreal cx = data.center_x >= 0
						   ? data.center_x
						   : ovi.base_width / 2.0;
				qreal cy = data.center_y >= 0
						   ? data.center_y
						   : ovi.base_height / 2.0;
				region.center = QPointF(cx, cy);
			}

			regions.push_back(region);
		}
	}

	overlay_dpr = (float)ui->preview->devicePixelRatioF();

	{
		std::lock_guard<std::mutex> lock(overlay_mutex);
		overlay_regions = regions;
	}

	ui->preview->SetOverlayRegions(std::move(regions));
}

RoiListItem *RoiEditor::FindListItemById(const QString &id)
{
	if (id.isEmpty())
		return nullptr;

	int count = ui->roiList->count();
	for (int idx = 0; idx < count; idx++) {
		auto item = dynamic_cast<RoiListItem *>(ui->roiList->item(idx));
		if (!item)
			continue;
		if (item->data(ROIData).value<RoiData>().id == id)
			return item;
	}

	return nullptr;
}

void RoiEditor::PreviewSelectRegion(const QString &id)
{
	auto item = FindListItemById(id);
	if (item && item != ui->roiList->currentItem())
		ui->roiList->setCurrentItem(item);
}

void RoiEditor::PreviewDeselectRegions()
{
	ui->roiList->setCurrentItem(nullptr);
	UpdatePreview();
}

void RoiEditor::PreviewRegionEdited(const QString &id, const QRect &canvasRect,
				    bool final)
{
	auto item = FindListItemById(id);
	if (!item || item->type() != RoiListItem::Manual)
		return;

	RoiData data = item->data(ROIData).value<RoiData>();
	data.posX = (uint32_t)std::max(canvasRect.x(), 0);
	data.posY = (uint32_t)std::max(canvasRect.y(), 0);
	data.width = (uint32_t)std::max(canvasRect.width(), 16);
	data.height = (uint32_t)std::max(canvasRect.height(), 16);
	item->setData(ROIData, QVariant::fromValue<RoiData>(data));

	if (item == currentItem) {
		QSignalBlocker b1(ui->roiPropPosX);
		QSignalBlocker b2(ui->roiPropPosY);
		QSignalBlocker b3(ui->roiPropSizeX);
		QSignalBlocker b4(ui->roiPropSizeY);
		ui->roiPropPosX->setValue(data.posX);
		ui->roiPropPosY->setValue(data.posY);
		ui->roiPropSizeX->setValue(data.width);
		ui->roiPropSizeY->setValue(data.height);
	}

	RegionItemsToData();
	UpdatePreview();
	/* Only push to encoders when the gesture ends to avoid churning
	 * encoder ROI maps (x264 rebuild cost) during a drag */
	if (final)
		UpdateEncoders();
}

void RoiEditor::PreviewCreateRegion(const QRect &canvasRect)
{
	auto item = new RoiListItem(RoiListItem::Manual);

	RoiData roi = {};
	roi.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
	roi.type = RoiListItem::Manual;
	roi.enabled = true;
	roi.posX = (uint32_t)std::max(canvasRect.x(), 0);
	roi.posY = (uint32_t)std::max(canvasRect.y(), 0);
	roi.width = (uint32_t)std::max(canvasRect.width(), 16);
	roi.height = (uint32_t)std::max(canvasRect.height(), 16);
	item->setData(ROIData, QVariant::fromValue<RoiData>(roi));

	ui->roiList->insertItem(0, item);
	ui->roiList->setCurrentItem(item);

	RefreshData();
	RegisterRegionHotkeys();
}

void RoiEditor::PreviewCenterEdited(const QString &id,
				    const QPoint &canvasPos, bool final)
{
	auto item = FindListItemById(id);
	if (!item || item->type() != RoiListItem::CenterFocus)
		return;

	RoiData data = item->data(ROIData).value<RoiData>();
	data.center_x = canvasPos.x();
	data.center_y = canvasPos.y();
	item->setData(ROIData, QVariant::fromValue<RoiData>(data));

	if (item == currentItem) {
		QSignalBlocker b1(ui->roiPropCenterPosX);
		QSignalBlocker b2(ui->roiPropCenterPosY);
		ui->roiPropCenterPosX->setValue(data.center_x);
		ui->roiPropCenterPosY->setValue(data.center_y);
	}

	RegionItemsToData();
	UpdatePreview();
	if (final)
		UpdateEncoders();
}

void RoiEditor::PreviewRubberBandChanged(const QRect &canvasRect)
{
	std::lock_guard<std::mutex> lock(overlay_mutex);
	overlay_rubber = canvasRect;
}

/*
 * Public slots
 */

void RoiEditor::ShowHideDialog()
{
	if (!isVisible()) {
		setVisible(true);
		CreateDisplay(true);
		RefreshSceneList();
		RegionItemsFromData();
		RefreshData();

		if (!geometry.isEmpty())
			restoreGeometry(geometry);
	} else {
		close();
	}
}

void RoiEditor::UpdateEncoders()
{
	OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
	if (!scene)
		return;

	const string uuid = obs_source_get_uuid(scene);

	std::vector<OBSEncoder> encoders;
	std::vector<OBSOutputAutoRelease> outputs;

	if (!enumerate_all_encoders) {
		outputs.push_back(obs_frontend_get_streaming_output());
		if (!ui->excludeRecordings->isChecked()) {
			outputs.push_back(obs_frontend_get_recording_output());
			outputs.push_back(
				obs_frontend_get_replay_buffer_output());
		}
		outputs.push_back(obs_get_output_by_name("encoder_preview"));

		// Find all video encoders that could reasonably be in use
		for (obs_output_t *output : outputs) {
			if (!output)
				continue;

			for (size_t idx = 0; idx < MAX_OUTPUT_VIDEO_ENCODERS;
			     idx++) {
				obs_encoder_t *enc =
					obs_output_get_video_encoder2(output,
								      idx);
				if (!enc)
					continue;
				if (obs_encoder_get_caps(enc) &
				    OBS_ENCODER_CAP_ROI)
					encoders.emplace_back(enc);
			}
		}
	} else {
		// Alternative more thorough option for special cases
		auto cb = [](void *param, obs_encoder_t *enc) {
			auto vec =
				static_cast<std::vector<OBSEncoder> *>(param);

			if (obs_encoder_get_type(enc) == OBS_ENCODER_VIDEO)
				vec->push_back(enc);

			return true;
		};

		obs_enum_encoders(cb, &encoders);
	}

	/* Build and publish an immutable snapshot; the tracker is the only
	 * code that touches encoders, and it only re-applies when the
	 * effective region list or encoder set actually changed. */
	auto snap = std::make_shared<RoiSnapshot>();

	obs_video_info ovi;
	if (obs_get_video_info(&ovi)) {
		snap->base_w = ovi.base_width;
		snap->base_h = ovi.base_height;
		snap->out_w = ovi.output_width;
		snap->out_h = ovi.output_height;
	}

	snap->enabled = ui->enableRoi->isChecked();
	snap->max_regions = ui->regionSafetyCap->isChecked() ? 250 : 0;
	snap->amf_live_updates = ui->amfLiveUpdates->isChecked();

	bool has_amf = false;
	for (obs_encoder_t *enc : encoders)
		has_amf |= RoiIsAmfEncoder(enc);
	ui->amfSafeModeLabel->setVisible(has_amf &&
					 !ui->amfLiveUpdates->isChecked());
	snap->scene = OBSGetWeakRef(scene);

	if (snap->enabled && roi_data.count(uuid)) {
		for (obs_data_t *data : roi_data[uuid]) {
			if (!obs_data_get_bool(data, "enabled"))
				continue;

			RoiRegionEntry entry;

			if (RegionIsTracked(data)) {
				auto type = static_cast<
					RoiListItem::RoiItemType>(
					obs_data_get_int(data, "type"));

				entry.is_tracked = true;
				entry.pinned = type == RoiListItem::Manual;
				entry.item_id =
					entry.pinned
						? obs_data_get_int(
							  data, "pin_item_id")
						: obs_data_get_int(
							  data,
							  "scene_item_id");
				entry.off_x = (int32_t)obs_data_get_int(
					data, "pin_offset_x");
				entry.off_y = (int32_t)obs_data_get_int(
					data, "pin_offset_y");
				entry.pin_w = (uint32_t)obs_data_get_int(
					data, "width");
				entry.pin_h = (uint32_t)obs_data_get_int(
					data, "height");
				entry.priority = (float)obs_data_get_double(
					data, "priority");
				entry.smoothing_type = (int)obs_data_get_int(
					data, "smoothing_type");
				entry.smoothing_steps = (int)obs_data_get_int(
					data, "smoothing_steps");
				entry.smoothing_priority =
					(float)obs_data_get_double(
						data, "smoothing_priority");

				snap->has_tracked = true;
			} else {
				ExpandStaticRegion(data, scene,
						   entry.static_rects);
				if (entry.static_rects.empty())
					continue;
			}

			snap->entries.push_back(std::move(entry));
		}
	}

	for (obs_encoder_t *enc : encoders)
		snap->encoders.emplace_back(OBSGetWeakRef(enc));

	GetRoiTracker()->Publish(std::move(snap));
	GetRoiTracker()->ApplyNow();
}

/*
 * Toolbar actions
 */

void RoiEditor::AddRegionItem(int type)
{
	auto item = new RoiListItem(type);
	RoiData roi = {};
	roi.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
	roi.type = type;
	roi.enabled = true;

	/* Sensible starting geometry */
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	if (type == RoiListItem::Manual) {
		roi.width = 250;
		roi.height = 250;
		roi.posX = ovi.base_width > 250 ? (ovi.base_width - 250) / 2
						: 0;
		roi.posY = ovi.base_height > 250 ? (ovi.base_height - 250) / 2
						 : 0;
	} else if (type == RoiListItem::CenterFocus) {
		roi.inner_radius_x = 300;
		roi.inner_radius_y = 300;
		roi.inner_steps = 1;
		roi.outer_steps = 1;
	}

	item->setData(ROIData, QVariant::fromValue<RoiData>(roi));

	ui->roiList->insertItem(0, item);
	ui->roiList->setCurrentItem(item);

	RefreshData();
	RegisterRegionHotkeys();
}

void RoiEditor::on_actionAddRoi_triggered()
{
	auto popup = QMenu(obs_module_text("ROI.AddMenu"), this);

	QAction *addSceneItemRoi =
		new QAction(obs_module_text("ROI.AddMenu.SceneItem"), this);
	QAction *addManualRoi =
		new QAction(obs_module_text("ROI.AddMenu.Manual"), this);
	QAction *addCenterRoi =
		new QAction(obs_module_text("ROI.AddMenu.CenterFocus"), this);
	QAction *addMaskRoi =
		new QAction(obs_module_text("ROI.AddMenu.Mask"), this);

	connect(addSceneItemRoi, &QAction::triggered,
		[this] { AddRegionItem(RoiListItem::SceneItem); });
	connect(addManualRoi, &QAction::triggered,
		[this] { AddRegionItem(RoiListItem::Manual); });
	connect(addCenterRoi, &QAction::triggered,
		[this] { AddRegionItem(RoiListItem::CenterFocus); });
	connect(addMaskRoi, &QAction::triggered,
		[this] { AddRegionItem(RoiListItem::Mask); });

	popup.insertAction(nullptr, addSceneItemRoi);
	popup.insertAction(addSceneItemRoi, addManualRoi);
	popup.insertAction(addManualRoi, addCenterRoi);
	popup.insertAction(addCenterRoi, addMaskRoi);

	popup.exec(QCursor::pos());
}

void RoiEditor::on_actionRemoveRoi_triggered()
{
	if (!currentItem)
		return;

	RoiListItem *item = currentItem;
	currentItem = nullptr;

	UnregisterRegionHotkey(
		item->data(ROIData).value<RoiData>().id);
	delete item;

	RefreshData();
}

void RoiEditor::MoveRoiItem(Direction direction)
{
	int idx = ui->roiList->currentRow();
	if (idx == -1)
		return;
	if (idx == 0 && direction == Up)
		return;
	if (idx == ui->roiList->count() - 1 && direction == Down)
		return;

	QSignalBlocker sb(ui->roiList);

	QListWidgetItem *item = ui->roiList->takeItem(idx);

	int offset = direction == Up ? -1 : 1;
	ui->roiList->insertItem(idx + offset, item);
	ui->roiList->setCurrentRow(idx + offset);
	item->setSelected(true);
}

void RoiEditor::on_actionRoiUp_triggered()
{
	MoveRoiItem(Direction::Up);
	RefreshData();
}
void RoiEditor::on_actionRoiDown_triggered()
{
	MoveRoiItem(Direction::Down);
	RefreshData();
}

/*
 * Signal handling
 */

void RoiEditor::SceneItemChanged(void *param, calldata_t *)
{
	RoiEditor *window = reinterpret_cast<RoiEditor *>(param);
	/* Queued: item_transform can fire on the graphics thread for group
	 * children. Encoders are NOT updated from here - tracked geometry is
	 * re-evaluated every frame by the tracker tick, which rate-limits
	 * encoder ROI rebuilds during continuous item movement. */
	QMetaObject::invokeMethod(window, "UpdatePreview",
				  Qt::QueuedConnection);
}

void RoiEditor::ItemRemovedOrAdded(void *param, calldata_t *)
{
	RoiEditor *window = reinterpret_cast<RoiEditor *>(param);
	// The "item_remove" signal comes in before the item is actually removed,
	// so defer the refresh to avoid getting the list from libobs before it is updated.
	QMetaObject::invokeMethod(window, "RefreshSceneItems",
				  Qt::QueuedConnection);
}

void RoiEditor::ConnectSceneSignals()
{
	sceneSignals.clear();

	OBSSourceAutoRelease source = obs_frontend_get_current_scene();
	signal_handler_t *signal = obs_source_get_signal_handler(source);
	if (!signal)
		return;

	sceneSignals.emplace_back(signal, "item_transform", SceneItemChanged,
				  this);
	sceneSignals.emplace_back(signal, "item_visible", SceneItemChanged,
				  this);
	sceneSignals.emplace_back(signal, "item_add", ItemRemovedOrAdded, this);
	sceneSignals.emplace_back(signal, "item_remove", ItemRemovedOrAdded,
				  this);
	sceneSignals.emplace_back(signal, "refresh", ItemRemovedOrAdded, this);
}

/*
 * Graphics rendering
 */

static void DrawROI(const obs_encoder_roi &roi, const float opacity,
		    gs_eparam_t *colour_param, const uint32_t blockSize,
		    const bool stepped)
{
	const uint32_t roi_left = roi.left / blockSize;
	const uint32_t roi_top = roi.top / blockSize;
	const uint32_t roi_right = (roi.right + blockSize - 1) / blockSize;
	const uint32_t roi_bottom = (roi.bottom + blockSize - 1) / blockSize;

	float red, green, blue;

	if (stepped) {
		/* Quantize to the bucket palette so on-screen colors match
		 * the histogram legend exactly */
		float rgb[3];
		RoiBucketColor(RoiPriorityBucket(roi.priority), rgb);
		red = rgb[0];
		green = rgb[1];
		blue = rgb[2];
	} else {
		red = roi.priority < 0.0f ? -roi.priority : 0.0f;
		green = roi.priority > 0.0f ? roi.priority : 0.0f;
		blue = std::max(0.5f - std::abs(roi.priority), 0.0f);
	}

	vec4 fillColor;
	vec4_set(&fillColor, red, green, blue, opacity);

	gs_matrix_push();
	gs_matrix_identity();

	gs_matrix_translate3f(roi_left, roi_top, 0.0f);
	gs_matrix_scale3f(roi_right - roi_left, roi_bottom - roi_top, 1.0f);

	gs_effect_set_vec4(colour_param, &fillColor);
	gs_draw(GS_TRISTRIP, 0, 0);

	gs_matrix_pop();
}

void RoiEditor::CreatePreviewTexture(RoiEditor *editor, uint32_t cx,
				     uint32_t cy)
{
	static size_t draw_until_layer = 1;

	if (!editor->texRender)
		editor->texRender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);

	if (!editor->rectFill) {
		gs_render_start(true);

		gs_vertex2f(0.0f, 0.0f);
		gs_vertex2f(1.0f, 0.0f);
		gs_vertex2f(0.0f, 1.0f);
		gs_vertex2f(1.0f, 1.0f);

		editor->rectFill = gs_render_save();
	}

	const uint32_t block_width =
		(cx + (editor->texBlockSize - 1)) / editor->texBlockSize;
	const uint32_t block_height =
		(cy + (editor->texBlockSize - 1)) / editor->texBlockSize;
	const float opacity = (float)editor->texOpacity / 100.0f;

	gs_texrender_reset(editor->texRender);

	if (gs_texrender_begin(editor->texRender, block_width, block_height)) {
		vec4 clear_color;
		vec4_zero(&clear_color);
		// Darken background with increasing opacity to increase contrast
		clear_color.w = opacity;

		gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);

		gs_ortho(0.0f, (float)block_width, 0.0f, (float)block_height,
			 -100.0f, 100.0f);

		gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_SOLID);
		gs_technique_t *tech = gs_effect_get_technique(effect, "Solid");
		gs_eparam_t *colour_param =
			gs_effect_get_param_by_name(effect, "color");

		gs_blend_state_push();
		gs_enable_blending(false);

		gs_technique_begin(tech);
		gs_technique_begin_pass(tech, 0);
		gs_load_vertexbuffer(editor->rectFill);

		editor->preview_roi_mutex.lock();
		// Regions have to be drawn back to front
		size_t ctr = 0;
		for (auto it = editor->preview_roi.rbegin();
		     it != editor->preview_roi.rend(); ++it, ++ctr) {
			if (editor->debug_draw && ctr > draw_until_layer)
				break;

			const obs_encoder_roi &roi = *it;
			DrawROI(roi, opacity, colour_param,
				editor->texBlockSize, editor->texStepped);

			// Immediately clear lmao
			if (editor->debug_draw_single && ctr < draw_until_layer)
				gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);
		}

		if (editor->debug_draw && ctr < draw_until_layer)
			draw_until_layer = 1;
		else if (editor->debug_draw)
			draw_until_layer++;

		editor->preview_roi_mutex.unlock();

		gs_load_vertexbuffer(nullptr);
		gs_technique_end_pass(tech);
		gs_technique_end(tech);

		gs_blend_state_pop();

		gs_texrender_end(editor->texRender);
	}

	editor->rebuild_texture = editor->debug_draw;
}

void RoiEditor::DrawPreview(void *data, uint32_t cx, uint32_t cy)
{
	RoiEditor *editor = static_cast<RoiEditor *>(data);

	obs_video_info ovi;
	obs_get_video_info(&ovi);

	int viewport_x, viewport_y;
	float scale;

	GetScaleAndCenterPos(ovi.base_width, ovi.base_height, cx, cy,
			     viewport_x, viewport_y, scale);

	int viewport_width = int(scale * float(ovi.base_width));
	int viewport_height = int(scale * float(ovi.base_height));

	/* Rebuild preview texture if necessary */
	if (editor->rebuild_texture)
		CreatePreviewTexture(editor, ovi.base_width, ovi.base_height);

	if (!editor->pointSampler) {
		gs_sampler_info point_sampler = {};
		point_sampler.max_anisotropy = 1;
		editor->pointSampler = gs_samplerstate_create(&point_sampler);
	}

	gs_viewport_push();
	gs_projection_push();

	gs_ortho(0.0f, float(ovi.base_width), 0.0f, float(ovi.base_height),
		 -100.0f, 100.0f);
	gs_set_viewport(viewport_x, viewport_y, viewport_width,
			viewport_height);

	if (editor->texOpacity < 100) {
		if (editor->previewSource) {
			OBSSourceAutoRelease source =
				obs_weak_source_get_source(
					editor->previewSource);
			obs_source_video_render(source);
		} else {
			obs_render_main_texture_src_color_only();
		}
	}

	/* Draw map texture if we have it */
	if (editor->texRender) {
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);

		gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_eparam_t *param =
			gs_effect_get_param_by_name(effect, "image");
		gs_texture_t *tex = gs_texrender_get_texture(editor->texRender);

		gs_effect_set_next_sampler(param, editor->pointSampler);
		gs_effect_set_texture_srgb(param, tex);

		const float texScale = (float)editor->texBlockSize;

		gs_matrix_push();
		gs_matrix_scale3f(texScale, texScale, 1.0f);

		while (gs_effect_loop(effect, "Draw"))
			gs_draw_sprite(tex, 0, 0, 0);

		gs_matrix_pop();

		gs_enable_framebuffer_srgb(previous);
	}

	/* Overlay pass: region outlines, resize handles, center markers and
	 * the drag-create rubber band. Same canvas-space ortho/viewport, so
	 * geometry maps 1:1; sizes are divided by the view scale to stay
	 * screen-constant. */
	{
		std::lock_guard<std::mutex> lock(editor->overlay_mutex);

		const bool haveOverlay = !editor->overlay_regions.empty() ||
					 !editor->overlay_rubber.isNull();

		if (haveOverlay && editor->rectFill) {
			gs_effect_t *solid =
				obs_get_base_effect(OBS_EFFECT_SOLID);
			gs_technique_t *tech =
				gs_effect_get_technique(solid, "Solid");
			gs_eparam_t *colParam =
				gs_effect_get_param_by_name(solid, "color");

			const float dpr = editor->overlay_dpr > 0.0f
						  ? editor->overlay_dpr
						  : 1.0f;
			const float t = 2.0f * dpr / scale;
			const float hs = 4.0f * dpr / scale;

			gs_blend_state_push();
			gs_enable_blending(true);
			gs_blend_function(GS_BLEND_SRCALPHA,
					  GS_BLEND_INVSRCALPHA);

			gs_technique_begin(tech);
			gs_technique_begin_pass(tech, 0);
			gs_load_vertexbuffer(editor->rectFill);

			auto quad = [&](float x, float y, float w, float h,
					const vec4 &col) {
				gs_matrix_push();
				gs_matrix_identity();
				gs_matrix_translate3f(x, y, 0.0f);
				gs_matrix_scale3f(w, h, 1.0f);
				gs_effect_set_vec4(colParam, &col);
				gs_draw(GS_TRISTRIP, 0, 0);
				gs_matrix_pop();
			};
			auto outline = [&](const QRectF &r, const vec4 &col) {
				const float x = (float)r.x();
				const float y = (float)r.y();
				const float w = (float)r.width();
				const float h = (float)r.height();
				quad(x, y, w, t, col);
				quad(x, y + h - t, w, t, col);
				quad(x, y + t, t, h - 2 * t, col);
				quad(x + w - t, y + t, t, h - 2 * t, col);
			};

			vec4 colSel, colNorm, colRubber;
			vec4_set(&colSel, 1.0f, 0.55f, 0.1f, 1.0f);
			vec4_set(&colNorm, 1.0f, 1.0f, 1.0f, 0.55f);
			vec4_set(&colRubber, 1.0f, 1.0f, 1.0f, 0.2f);

			for (const OverlayRegion &region :
			     editor->overlay_regions) {
				const vec4 &col = region.selected ? colSel
								  : colNorm;

				if (!region.rect.isNull())
					outline(region.rect, col);

				if (region.selected && region.movable &&
				    !region.rect.isNull()) {
					const QRectF &r = region.rect;
					const float xs[3] = {
						(float)r.left(),
						(float)(r.left() +
							r.width() / 2),
						(float)r.right()};
					const float ys[3] = {
						(float)r.top(),
						(float)(r.top() +
							r.height() / 2),
						(float)r.bottom()};

					for (int ix = 0; ix < 3; ix++) {
						for (int iy = 0; iy < 3;
						     iy++) {
							if (ix == 1 && iy == 1)
								continue;
							quad(xs[ix] - hs,
							     ys[iy] - hs,
							     hs * 2, hs * 2,
							     colSel);
						}
					}
				}

				if (region.hasCenter) {
					const float cl = 12.0f * dpr / scale;
					const float cx2 =
						(float)region.center.x();
					const float cy2 =
						(float)region.center.y();
					quad(cx2 - cl, cy2 - t / 2, cl * 2, t,
					     col);
					quad(cx2 - t / 2, cy2 - cl, t, cl * 2,
					     col);
				}
			}

			if (!editor->overlay_rubber.isNull()) {
				QRectF r = editor->overlay_rubber;
				quad((float)r.x(), (float)r.y(),
				     (float)r.width(), (float)r.height(),
				     colRubber);
				outline(r, colSel);
			}

			gs_load_vertexbuffer(nullptr);
			gs_technique_end_pass(tech);
			gs_technique_end(tech);
			gs_blend_state_pop();
		}
	}

	gs_projection_pop();
	gs_viewport_pop();
}

/*
 * Loading/Saving data from/to scene collection
 */

void RoiEditor::LoadRoisFromOBSData(obs_data_t *obj)
{
	ui->enableRoi->setChecked(obs_data_get_bool(obj, "enabled"));
	ui->excludeRecordings->setChecked(
		obs_data_get_bool(obj, "ignore_recording_encoder"));
	ui->amfLiveUpdates->setChecked(
		obs_data_get_bool(obj, "amf_live_updates"));

	debug_draw = obs_data_get_bool(obj, "debug_draw");
	debug_draw_single = obs_data_get_bool(obj, "debug_draw_single");
	enumerate_all_encoders =
		obs_data_get_bool(obj, "enumerate_all_encoders");

	if (const char *geo = obs_data_get_string(obj, "window_geometry"))
		geometry = QByteArray::fromBase64(geo);

	if (obs_data_has_user_value(obj, "opacity"))
		ui->previewOpacity->setValue(obs_data_get_int(obj, "opacity"));

	obs_data_set_default_bool(obj, "preview_stepped", true);
	ui->previewStepped->setChecked(
		obs_data_get_bool(obj, "preview_stepped"));

	obs_data_set_default_bool(obj, "region_safety_cap", true);
	ui->regionSafetyCap->setChecked(
		obs_data_get_bool(obj, "region_safety_cap"));

	OBSDataAutoRelease scenes = obs_data_get_obj(obj, "scenes");
	obs_data_item *item = obs_data_first(scenes);

	UnregisterRegionHotkeys();
	roi_data.clear();

	while (item) {
		const char *uuid = obs_data_item_get_name(item);

		OBSDataArrayAutoRelease arr = obs_data_item_get_array(item);
		size_t count = obs_data_array_count(arr);

		for (size_t idx = 0; idx < count; idx++) {
			OBSDataAutoRelease roi = obs_data_array_item(arr, idx);
			/* Regions saved before ids existed get a stable one
			 * assigned at load so hotkeys/automation can address
			 * them; it persists on next save. */
			if (!obs_data_has_user_value(roi, "id")) {
				QString id = QUuid::createUuid().toString(
					QUuid::WithoutBraces);
				obs_data_set_string(roi, "id",
						    id.toUtf8().constData());
			}

			/* Migrate pre-X/Y Center Focus radii: old model was
			 * a single (Y) radius with an optional stretch by the
			 * canvas aspect ratio on X */
			if (obs_data_get_int(roi, "type") ==
				    RoiListItem::CenterFocus &&
			    !obs_data_has_user_value(roi,
						     "center_radius_inner_x")) {
				obs_video_info ovi = {};
				obs_get_video_info(&ovi);
				const double aspect =
					ovi.base_height
						? (double)ovi.base_width /
							  ovi.base_height
						: 1.0;

				int64_t iy = obs_data_get_int(
					roi, "center_radius_inner");
				bool ia = obs_data_get_bool(
					roi, "center_aspect_inner");
				obs_data_set_int(roi, "center_radius_inner_y",
						 iy);
				obs_data_set_int(
					roi, "center_radius_inner_x",
					ia ? (int64_t)(iy * aspect) : iy);
				obs_data_set_bool(roi, "center_lock_inner",
						  !ia);

				int64_t oy = obs_data_get_int(
					roi, "center_radius_outer");
				bool oa = obs_data_get_bool(
					roi, "center_aspect_outer");
				obs_data_set_int(roi, "center_radius_outer_y",
						 oy);
				obs_data_set_int(
					roi, "center_radius_outer_x",
					oa ? (int64_t)(oy * aspect) : oy);
				obs_data_set_bool(roi, "center_lock_outer",
						  !oa);
			}

			roi_data[uuid].emplace_back(std::move(roi));
		}

		obs_data_item_next(&item);
	}

	RegisterRegionHotkeys();
	UpdateMaskWatcher();
}

void RoiEditor::SaveRoisToOBSData(obs_data_t *obj) const
{
	OBSDataAutoRelease scenes = obs_data_create();

	for (const auto &item : roi_data) {
		obs_data_array_t *scene = obs_data_array_create();

		for (const auto &roi : item.second) {
			/* Persist hotkey bindings with the region */
			auto it = hotkeyPairs.find(
				obs_data_get_string(roi, "id"));
			if (it != hotkeyPairs.end()) {
				obs_data_array_t *a0 = nullptr;
				obs_data_array_t *a1 = nullptr;
				obs_hotkey_pair_save(it->second.first, &a0,
						     &a1);
				if (a0) {
					obs_data_set_array(roi,
							   "hotkey_enable",
							   a0);
					obs_data_array_release(a0);
				}
				if (a1) {
					obs_data_set_array(roi,
							   "hotkey_disable",
							   a1);
					obs_data_array_release(a1);
				}
			}

			obs_data_array_push_back(scene, roi);
		}

		obs_data_set_array(scenes, item.first.c_str(), scene);
		obs_data_array_release(scene);
	}

	if (debug_draw) {
		obs_data_set_bool(obj, "debug_draw", debug_draw);
		obs_data_set_bool(obj, "debug_draw_single", debug_draw_single);
	}

	obs_data_set_bool(obj, "enabled", ui->enableRoi->isChecked());
	obs_data_set_obj(obj, "scenes", scenes);
	obs_data_set_int(obj, "opacity", ui->previewOpacity->value());
	obs_data_set_bool(obj, "preview_stepped",
			  ui->previewStepped->isChecked());
	obs_data_set_bool(obj, "region_safety_cap",
			  ui->regionSafetyCap->isChecked());
	obs_data_set_string(obj, "window_geometry",
			    saveGeometry().toBase64().constData());
	obs_data_set_bool(obj, "enumerate_all_encoders",
			  enumerate_all_encoders);
	obs_data_set_bool(obj, "ignore_recording_encoder",
			  ui->excludeRecordings->isChecked());
	obs_data_set_bool(obj, "amf_live_updates",
			  ui->amfLiveUpdates->isChecked());
}

/*
 * RoiData
 */

RoiData RoiData::fromObsData(obs_data_t *obj)
{
	RoiData data{};

	data.id = obs_data_get_string(obj, "id");
	data.name = obs_data_get_string(obj, "name");
	data.type = (int)obs_data_get_int(obj, "type");
	data.scene_item_name = obs_data_get_string(obj, "scene_item_name");
	data.posX = obs_data_get_int(obj, "x");
	data.posY = obs_data_get_int(obj, "y");
	data.width = obs_data_get_int(obj, "width");
	data.height = obs_data_get_int(obj, "height");
	data.inner_radius_x = obs_data_get_int(obj, "center_radius_inner_x");
	data.inner_radius_y = obs_data_get_int(obj, "center_radius_inner_y");
	data.inner_steps = obs_data_get_int(obj, "center_steps_inner");
	data.inner_lock = obs_data_has_user_value(obj, "center_lock_inner")
				  ? obs_data_get_bool(obj,
						      "center_lock_inner")
				  : true;
	data.outer_lock = obs_data_has_user_value(obj, "center_lock_outer")
				  ? obs_data_get_bool(obj,
						      "center_lock_outer")
				  : true;
	data.inner_circle = obs_data_get_bool(obj, "center_circle");
	data.outer_radius_x = obs_data_get_int(obj, "center_radius_outer_x");
	data.outer_radius_y = obs_data_get_int(obj, "center_radius_outer_y");
	data.outer_steps = obs_data_get_int(obj, "center_steps_outer");
	data.outer_priority =
		(float)obs_data_get_double(obj, "center_priority_outer");
	data.mask_path = obs_data_get_string(obj, "mask_path");
	data.smoothing_steps = obs_data_get_int(obj, "smoothing_steps");
	data.smoothing_type = obs_data_get_int(obj, "smoothing_type");
	data.smoothing_priority =
		obs_data_get_double(obj, "smoothing_priority");
	data.enabled = obs_data_get_bool(obj, "enabled");
	data.priority = (float)obs_data_get_double(obj, "priority");

	// Leave these as default values unless specified otherwise
	if (obs_data_has_user_value(obj, "scene_item_id"))
		data.scene_item_id = obs_data_get_int(obj, "scene_item_id");
	if (obs_data_has_user_value(obj, "center_x"))
		data.center_x = obs_data_get_int(obj, "center_x");
	if (obs_data_has_user_value(obj, "center_y"))
		data.center_y = obs_data_get_int(obj, "center_y");
	if (obs_data_has_user_value(obj, "pin_item_id")) {
		data.pin_item_id = obs_data_get_int(obj, "pin_item_id");
		data.pin_offset_x =
			(int32_t)obs_data_get_int(obj, "pin_offset_x");
		data.pin_offset_y =
			(int32_t)obs_data_get_int(obj, "pin_offset_y");
	}

	return data;
}

/*
 * RoiListItem
 */

QVariant RoiListItem::data(int role) const
{
	if (role == ROIData)
		return QVariant::fromValue<RoiData>(roi);

	return QListWidgetItem::data(role);
}

void RoiListItem::setData(int role, const QVariant &value)
{
	if (role != ROIData) {
		QListWidgetItem::setData(role, value);
		return;
	}

	roi = value.value<RoiData>();

	QString desc;

	// This needs to be prettier at some point
	if (!roi.enabled) {
		desc += "[";
		desc += obs_module_text("ROI.Item.DisabledPrefix");
		desc += "] ";
	}

	if (!roi.name.isEmpty()) {
		desc += roi.name;
	} else if (type() == Manual) {
		desc += QString(obs_module_text("ROI.Item.ManualRegion"))
				.arg(roi.width)
				.arg(roi.height)
				.arg(roi.posX)
				.arg(roi.posY);
	} else if (type() == SceneItem) {
		desc += QString(obs_module_text("ROI.Item.SceneItem"))
				.arg(roi.scene_item_name)
				.arg(roi.scene_item_id);
	} else if (type() == Mask) {
		desc += QString(obs_module_text("ROI.Item.Mask"))
				.arg(QFileInfo(roi.mask_path).fileName());
		if (!roi.mask_path.isEmpty() &&
		    !QFileInfo::exists(roi.mask_path))
			desc += obs_module_text("ROI.Item.MaskMissing");
	} else {
		desc += obs_module_text("ROI.Item.CenterFocus");
	}

	setText(desc);
}

/*
 * Frontend Event Handlers
 */

static void SaveRoiEditor(obs_data_t *save_data, bool saving, void *)
{
	if (saving) {
		OBSDataAutoRelease obj = obs_data_create();
		roi_edit->SaveRoisToOBSData(obj);
		obs_data_set_obj(save_data, "roi", obj);
	} else {
		OBSDataAutoRelease obj = obs_data_get_obj(save_data, "roi");
		if (obj)
			roi_edit->LoadRoisFromOBSData(obj);
	}
}

/*
 * Watchdog: encoder errors and unclean exits
 */

static constexpr const char *kIssuesUrl =
	"https://github.com/krusherdom/obs-roi-ui/issues/new";

/* Set at load if the previous session ended with ROI on an active AMF
 * encoder (freeze/crash); reported once OBS has finished loading. */
static bool previous_session_unclean = false;

/* One stop-signal connection per frontend output kind. Outputs can be
 * destroyed and recreated between sessions (e.g. the enhanced-broadcasting
 * multitrack output), so hold a weak ref and only disconnect if the output
 * still exists; a destroyed output takes its signal handler with it. */
enum OutputKind { kOutStream, kOutRecord, kOutReplay, kOutCount };
static OBSWeakOutputAutoRelease hooked_outputs[kOutCount];

static void OutputStopped(void *, calldata_t *cd);

static void UnhookOutput(OutputKind kind)
{
	OBSOutputAutoRelease output =
		obs_weak_output_get_output(hooked_outputs[kind]);
	if (output)
		signal_handler_disconnect(obs_output_get_signal_handler(output),
					  "stop", OutputStopped, nullptr);
	hooked_outputs[kind] = nullptr;
}

static void UnhookAllOutputs()
{
	for (int kind = 0; kind < kOutCount; kind++)
		UnhookOutput(static_cast<OutputKind>(kind));
}

void RoiHandleEncoderError(const char *output_name)
{
	RoiTracker *tracker = GetRoiTracker();
	if (tracker->IsHalted() || tracker->GetAppliedInfo().region_count == 0)
		return;

	RoiAppliedInfo info = tracker->Halt("encoder error");

	QString name = QString::fromUtf8(output_name ? output_name : "");
	QString encoders = QString::fromStdString(info.encoders);
	size_t count = info.region_count;

	QMetaObject::invokeMethod(
		roi_edit,
		[name, encoders, count]() {
			/* Reflect the halt in the UI; unchecking does not
			 * resume (only checking does) */
			roi_edit->ui->enableRoi->setChecked(false);
			roi_edit->ShowErrorNotice(false, name, encoders, count);
		},
		Qt::QueuedConnection);
}

static void OutputStopped(void *, calldata_t *cd)
{
	const int code = (int)calldata_int(cd, "code");
	if (code != OBS_OUTPUT_ENCODE_ERROR)
		return;

	obs_output_t *output =
		static_cast<obs_output_t *>(calldata_ptr(cd, "output"));
	RoiHandleEncoderError(output ? obs_output_get_name(output) : nullptr);
}

static void HookOutput(OutputKind kind, obs_output_t *output)
{
	UnhookOutput(kind);
	if (!output)
		return;
	signal_handler_connect(obs_output_get_signal_handler(output), "stop",
			       OutputStopped, nullptr);
	hooked_outputs[kind] = obs_output_get_weak_output(output);
}

void RoiEditor::ForceAmfSafeMode()
{
	if (ui->amfLiveUpdates->isChecked()) {
		blog(LOG_WARNING,
		     "[obs-roi-ui] forcing AMD safe mode after an unclean exit");
		ui->amfLiveUpdates->setChecked(false);
	}
}

static QString ConfigSubdir(const char *sub)
{
	char *path = os_get_config_path_ptr(sub);
	QString result = QString::fromUtf8(path ? path : "");
	bfree(path);
	return result;
}

void RoiEditor::ShowErrorNotice(bool unclean_exit, const QString &output_name,
				const QString &encoders, size_t region_count)
{
	QString text;
	if (unclean_exit) {
		text = QString::fromUtf8(obs_module_text("ROI.Error.UncleanText"));
	} else {
		text = QString::fromUtf8(obs_module_text("ROI.Error.EncoderText"))
			       .arg(output_name.isEmpty() ? QStringLiteral("?")
							  : output_name,
				    encoders.isEmpty() ? QStringLiteral("?")
						       : encoders)
			       .arg(region_count);
	}

	auto *box = new QMessageBox(
		QMessageBox::Warning,
		QString::fromUtf8(obs_module_text("ROI.Error.Title")), text,
		QMessageBox::NoButton,
		static_cast<QWidget *>(obs_frontend_get_main_window()));
	box->setAttribute(Qt::WA_DeleteOnClose);
	box->setWindowModality(Qt::NonModal);

	QPushButton *report = box->addButton(
		QString::fromUtf8(obs_module_text("ROI.Error.Report")),
		QMessageBox::ActionRole);
	QPushButton *folder = box->addButton(
		QString::fromUtf8(obs_module_text(unclean_exit
							  ? "ROI.Error.OpenCrashes"
							  : "ROI.Error.OpenLogs")),
		QMessageBox::ActionRole);
	box->addButton(QMessageBox::Close);

	const QString title =
		unclean_exit
			? QStringLiteral("OBS froze/crashed with ROI on AMD encoder")
			: QStringLiteral("Encoder error with ROI: %1")
				  .arg(encoders.isEmpty() ? QStringLiteral("unknown encoder")
							  : encoders);

	QString body;
	body += QStringLiteral("**What happened**\n");
	body += unclean_exit
			? QStringLiteral("OBS did not shut down cleanly while ROI was applied to an AMD encoder (freeze or crash).\n\n")
			: QStringLiteral("The `%1` output stopped with an encoder error while ROI was applied.\n\n")
				  .arg(output_name);
	body += QStringLiteral("**Details (filled in automatically)**\n");
	body += QStringLiteral("- ROI Editor Plus version: %1\n").arg(QString::fromUtf8(PLUGIN_VERSION));
	body += QStringLiteral("- OBS version: %1\n").arg(QString::fromUtf8(obs_get_version_string()));
	if (!unclean_exit) {
		body += QStringLiteral("- Encoder(s): %1\n").arg(encoders);
		body += QStringLiteral("- Region count: %1\n").arg(region_count);
	}
	body += QStringLiteral("- AMD live ROI updates: %1\n")
			.arg(ui->amfLiveUpdates->isChecked() ? QStringLiteral("on")
							     : QStringLiteral("off (safe mode)"));
	body += QStringLiteral("- GPU: <please fill in>\n\n");
	body += QStringLiteral("**OBS log**\nPlease paste the link from Help > Log Files > Upload Current Log File");
	body += unclean_exit ? QStringLiteral(" (or Upload Previous Log File), and attach the newest file from the crashes folder if there is one.\n")
			     : QStringLiteral(".\n");

	QUrlQuery query;
	query.addQueryItem(QStringLiteral("title"), title);
	query.addQueryItem(QStringLiteral("body"), body);
	QUrl url(QString::fromUtf8(kIssuesUrl));
	url.setQuery(query);

	const QString folderPath = ConfigSubdir(unclean_exit ? "obs-studio/crashes"
							     : "obs-studio/logs");

	connect(box, &QMessageBox::buttonClicked, box,
		[report, folder, url, folderPath](QAbstractButton *button) {
			if (button == report)
				QDesktopServices::openUrl(url);
			else if (button == folder && !folderPath.isEmpty())
				QDesktopServices::openUrl(
					QUrl::fromLocalFile(folderPath));
		});

	box->show();
}

static void OBSEvent(obs_frontend_event event, void *)
{
	switch (event) {
	/* FINISHED_LOADING/SCENE_COLLECTION_CHANGED: without these, scene
	 * signals were only connected after the first manual scene switch,
	 * leaving item tracking dead from startup until then. */
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		if (previous_session_unclean) {
			/* Safe mode is the default, so forcing it alone would
			 * not stop a repeat freeze: also turn ROI off until the
			 * user re-enables it. */
			previous_session_unclean = false;
			roi_edit->ForceAmfSafeMode();
			roi_edit->ui->enableRoi->setChecked(false);
			roi_edit->ShowErrorNotice(true, QString(), QString(), 0);
		}
		[[fallthrough]];
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		roi_edit->UpdateEncoders();
		roi_edit->ConnectSceneSignals();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED: {
		OBSOutputAutoRelease out = obs_frontend_get_streaming_output();
		HookOutput(kOutStream, out);
		roi_edit->UpdateEncoders();
		GetRoiTracker()->OutputsChanged();
		break;
	}
	case OBS_FRONTEND_EVENT_RECORDING_STARTED: {
		OBSOutputAutoRelease out = obs_frontend_get_recording_output();
		HookOutput(kOutRecord, out);
		roi_edit->UpdateEncoders();
		GetRoiTracker()->OutputsChanged();
		break;
	}
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTED: {
		OBSOutputAutoRelease out =
			obs_frontend_get_replay_buffer_output();
		HookOutput(kOutReplay, out);
		roi_edit->UpdateEncoders();
		GetRoiTracker()->OutputsChanged();
		break;
	}
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
	case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED:
		GetRoiTracker()->OutputsChanged();
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		UnhookAllOutputs();
		break;
	default:
		break;
	}
}

/*
 * C stuff
 */

extern "C" void InitRoiEditor()
{
	auto action =
		static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(
			obs_module_text("ROIEditor")));
	auto window =
		static_cast<QMainWindow *>(obs_frontend_get_main_window());

	/* Push translation function so that strings in .ui file are translated */
	obs_frontend_push_ui_translation(obs_module_get_string);
	roi_edit = new RoiEditor(window);
	obs_frontend_pop_ui_translation();

	obs_frontend_add_save_callback(SaveRoiEditor, nullptr);
	obs_frontend_add_event_callback(OBSEvent, nullptr);

	/* A marker left behind means the last session froze or crashed while
	 * ROI was applied to an active AMF encoder */
	previous_session_unclean = RoiMarkerExists();
	if (previous_session_unclean)
		blog(LOG_WARNING,
		     "[obs-roi-ui] previous session ended uncleanly while ROI was applied to an AMD encoder");
	GetRoiTracker()->RemoveMarker();

	GetRoiTracker()->Start();

	QAction::connect(action, &QAction::triggered, roi_edit,
			 &RoiEditor::ShowHideDialog);
}

extern "C" void FreeRoiEditor()
{
	GetRoiTracker()->Stop();
	UnhookAllOutputs();
	/* Clean shutdown: not a freeze/crash */
	GetRoiTracker()->RemoveMarker();
}

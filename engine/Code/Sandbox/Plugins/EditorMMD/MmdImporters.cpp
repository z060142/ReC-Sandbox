// EditorMMD - the asset importers: .pmx / .pmd -> MMD Model, .vmd -> Animation, .vpd (pose) -> Animation
// that holds the pose (the converter turns the pose into a two-key motion; everything after that is the dance path).
//
// A camera VMD (camera keys only) goes through the same importer and the same target dialog: it becomes anim/<name>.mmdcam
// (asset type MmdCamera) next to the model.
// One importer per extension and one asset type each, so the stock import dialog shows one check box.
// The conversion runs in GetAssetNames (into a scratch folder - nothing in the project changes, as the FBX importer runs
// RC into a temp folder there); ImportAssets copies the result in. GetAssetNames returns only the primary asset's sidecar,
// so a re-import asks "overwrite?" once.
#include "StdAfx.h"

#include "MmdImport.h"

#include <AssetSystem/Asset.h>
#include <AssetSystem/AssetImportContext.h>
#include <AssetSystem/AssetImporter.h>
#include <QtUtil.h>

#include <CryString/CryPath.h>
#include <ThreadingUtils.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace
{

const char* const kModelPlanKey = "mmd.modelplan";
const char* const kMotionPlanKey = "mmd.motionplan";
const char* const kMusicPlanKey = "mmd.musicplan";

QString FileOf(const CAssetImportContext& ctx)
{
	return QFileInfo(QtUtil::ToQString(ctx.GetInputFilePath())).fileName();
}

struct STargetChoice
{
	bool    accepted = false;
	string  record;
	QString name;
	bool    loop = false;
};

//! The options step of a dance import: which MMD Model it is baked for, the animation name, loop. Main thread.
//! `camera`: a camera VMD - the same choice of model (its scale and folder), the name, no loop. `light`: a light-only VMD - the
//! model whose folder it goes into, the name, no loop.
STargetChoice AskTarget(const QString& vmdAbs, const string& dropFolder, bool camera, const QString& found, bool light = false)
{
	STargetChoice                            choice;
	const std::vector<MmdImport::SModelEntry> models = MmdImport::ListModels();
	if (models.empty())
		return choice;
	const bool pose = MmdImport::IsPoseFile(vmdAbs);
	QDialog    dlg;
	dlg.setWindowTitle(light ? QObject::tr("Import MMD Light") : camera ? QObject::tr("Import MMD Camera") : (pose ? QObject::tr("Import MMD Pose") : QObject::tr("Import MMD Dance")));
	QVBoxLayout* pMain = new QVBoxLayout(&dlg);
	pMain->addWidget(new QLabel((light ? QObject::tr("Light motion: %1 (%2)") : camera ? QObject::tr("Camera motion: %1 (%2)")
	                             : (pose ? QObject::tr("Pose: %1 (%2)") : QObject::tr("Dance: %1 (%2)")))
	                            .arg(QFileInfo(vmdAbs).fileName(), found)));
	QFormLayout* pForm = new QFormLayout();
	QComboBox*   pModel = new QComboBox();
	int          pre = 0;   // newest import first (ListModels order)
	string       drop = PathUtil::ToUnixPath(dropFolder);
	if (drop.size() > 5 && !stricmp(drop.substr(drop.size() - 5).c_str(), "/anim"))
		drop = drop.substr(0, drop.size() - 5);
	for (size_t i = 0; i < models.size(); ++i)
	{
		pModel->addItem(QString("%1   (%2)").arg(models[i].name, QtUtil::ToQString(models[i].folder)));
		if (!drop.empty() && !stricmp(models[i].folder.c_str(), drop.c_str()))
			pre = int(i);
	}
	pModel->setCurrentIndex(pre);
	pForm->addRow(QObject::tr("Model"), pModel);
	QLineEdit* pName = new QLineEdit(MmdImport::SanitizeName(QFileInfo(vmdAbs).completeBaseName()));
	pName->setToolTip(light ? QObject::tr("Light name (file anim/<name>.mmdlight); ASCII letters, digits, _")
	                  : camera ? QObject::tr("Camera name (file anim/<name>.mmdcam; its light keys, if any, become anim/<name>.mmdlight); ASCII letters, digits, _")
	                           : QObject::tr("Animation name (file anim/<name>.caf and the model's animation list); ASCII letters, digits, _"));
	pForm->addRow(light ? QObject::tr("Light name") : camera ? QObject::tr("Camera name") : QObject::tr("Animation name"), pName);
	QCheckBox* pLoop = new QCheckBox(QObject::tr("Loop (cycle flag in the .caf)"), &dlg);
	if (!camera && !light)
		pForm->addRow(QString(), pLoop);
	else
		pLoop->hide();
	pMain->addLayout(pForm);
	QDialogButtonBox* pButtons = new QDialogButtonBox();
	pButtons->addButton(QObject::tr("Import"), QDialogButtonBox::AcceptRole);
	pButtons->addButton(QDialogButtonBox::Cancel);
	QObject::connect(pButtons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(pButtons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	pMain->addWidget(pButtons);
	if (dlg.exec() != QDialog::Accepted)
		return choice;
	choice.accepted = true;
	choice.record = models[size_t(pModel->currentIndex())].record;
	choice.name = MmdImport::SanitizeName(pName->text());
	choice.loop = pLoop->isChecked();
	return choice;
}

struct SModelChoice
{
	bool                     accepted = false;
	MmdImport::SModelOptions options;
};

//! The options step of a model import: name, scale (with the height it gives), flip V; the folder it
//! goes to and whether that re-imports an earlier import. Presets: `preset` (the earlier import's options, else the converter's
//! defaults). Main thread.
SModelChoice AskModelOptions(const MmdImport::SModelInfo& info, const string& dropFolder, const MmdImport::SModelOptions& preset)
{
	SModelChoice choice;
	QDialog      dlg;
	dlg.setWindowTitle(QObject::tr("Import MMD Model"));
	QVBoxLayout* pMain = new QVBoxLayout(&dlg);
	QLabel*      pWhat = new QLabel(QObject::tr("Model: %1 - %2\n%3 vertices, %4 materials, %5 bones, %6 rigid bodies")
	                                .arg(QFileInfo(info.pmx).fileName(), info.displayName.isEmpty() ? info.assetName : info.displayName)
	                                .arg(info.vertices).arg(info.materials).arg(info.bones).arg(info.rigidBodies));
	pMain->addWidget(pWhat);
	QFormLayout* pForm = new QFormLayout();
	// what the model is - one combo, preset by the earlier import or by what the converter saw (humanoid skeleton, size)
	QWidget*     pKindRow = new QWidget();
	QHBoxLayout* pKindLay = new QHBoxLayout(pKindRow);
	pKindLay->setContentsMargins(0, 0, 0, 0);
	QComboBox*   pKind = new QComboBox();
	pKind->setAccessibleName(QObject::tr("Kind"));
	pKind->addItem(QObject::tr("Character"), "character");
	pKind->addItem(QObject::tr("Prop"), "prop");
	pKind->addItem(QObject::tr("Stage"), "stage");
	pKind->setToolTip(QObject::tr("Character: dances (VMD), physics, everything.\nProp: an accessory MMD attaches to a character's bone (外部親) - "
	                              "an MMD Model too; drop it on a character in the viewport to put it in the right hand, MMD Tool > Attach for another bone.\n"
	                              "Stage: scenery without a dance - one static mesh drawn like level geometry (casts and receives shadows), no bones, "
	                              "physics or morphs."));
	const QString suggested = MmdImport::SuggestKind(info, preset.scale);
	const QString presetKind = preset.kind.isEmpty() ? suggested : preset.kind;
	pKind->setCurrentIndex(std::max(0, pKind->findData(presetKind)));
	QLabel* pKindWhy = new QLabel();
	pKindWhy->setWordWrap(true);
	pKindLay->addWidget(pKind);
	pKindLay->addWidget(pKindWhy, 1);
	pForm->addRow(QObject::tr("Kind"), pKindRow);
	QLineEdit*   pName = new QLineEdit(preset.forcedName.isEmpty() ? info.assetName : preset.forcedName);
	pName->setAccessibleName(QObject::tr("Name"));
	pName->setToolTip(QObject::tr("Asset name: the model's folder and file names (<name>.cdf, <name>.physics.json, ...); ASCII letters, digits, _"));
	pForm->addRow(QObject::tr("Name"), pName);
	QWidget*        pScaleRow = new QWidget();
	QHBoxLayout*    pScaleLay = new QHBoxLayout(pScaleRow);
	pScaleLay->setContentsMargins(0, 0, 0, 0);
	QDoubleSpinBox* pScale = new QDoubleSpinBox();
	pScale->setAccessibleName(QObject::tr("Scale"));
	pScale->setDecimals(4);
	pScale->setRange(0.0001, 100.0);
	pScale->setSingleStep(0.01);
	pScale->setValue(double(preset.scale));
	const double shownScale = pScale->value();   // the preset as the box shows it (4 decimals)
	pScale->setToolTip(QObject::tr("Metres per MMD unit. 0.08 (the default) makes a typical MMD character about 1.6 m tall; change it only for a "
	                               "model built at another size. Re-import and Rebuild Physics keep the value."));
	QLabel* pHeight = new QLabel();
	pScaleLay->addWidget(pScale);
	pScaleLay->addWidget(new QLabel(QObject::tr("m per MMD unit")));
	pScaleLay->addWidget(pHeight, 1);
	pForm->addRow(QObject::tr("Scale"), pScaleRow);
	QCheckBox* pFlip = new QCheckBox(QObject::tr("Flip texture V (only for a model whose textures show upside down)"));
	pFlip->setAccessibleName(QObject::tr("Flip V"));
	pFlip->setChecked(preset.flipV);
	pFlip->setToolTip(QObject::tr("PMX texture coordinates start top-left like the engine's, so a normal model needs no flip."));
	pForm->addRow(QObject::tr("Flip V"), pFlip);
	// the cape drape step before the model is used (models with a VCloth part; others skip it with a log line)
	QCheckBox* pDrape = new QCheckBox(QObject::tr("Place the model and preview its cloth drape (cape) right after the import"));
	pDrape->setAccessibleName(QObject::tr("Preview drape"));
	pDrape->setChecked(preset.previewDrape);
	pDrape->setToolTip(QObject::tr("The model is placed in front of the camera, the MMD Tool opens and the cloth part settles on the body (Drape panel). "
	                               "Bake makes the settled shape the cape's shape; Cancel keeps the authored one. Needs an open level."));
	pForm->addRow(QObject::tr("Drape"), pDrape);
	QLabel* pFolder = new QLabel();
	pFolder->setWordWrap(true);
	pForm->addRow(QObject::tr("Folder"), pFolder);
	pMain->addLayout(pForm);
	QDialogButtonBox* pButtons = new QDialogButtonBox();
	QPushButton*      pImport = pButtons->addButton(QObject::tr("Import"), QDialogButtonBox::AcceptRole);
	pButtons->addButton(QDialogButtonBox::Cancel);
	QObject::connect(pButtons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(pButtons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	pMain->addWidget(pButtons);
	auto refresh = [&]() {
		const float s = float(pScale->value());
		if (info.hasBox)
			pHeight->setText(QObject::tr("height %1 m, width %2 m").arg((info.boxMax[1] - info.boxMin[1]) * s, 0, 'f', 2)
			                 .arg((info.boxMax[0] - info.boxMin[0]) * s, 0, 'f', 2));
		const QString name = pName->text().trimmed().isEmpty() ? info.assetName : MmdImport::SanitizeName(pName->text());
		const string  folder = MmdImport::ModelFolderFor(dropFolder, name);
		const QString abs = MmdImport::GameToAbsolute(folder);
		const bool    reimport = QFileInfo::exists(abs + "/" + name + "." + MmdImport::kModelExt);
		const bool    foreign = !reimport && QFileInfo::exists(abs + "/" + name + ".cdf");
		QString       text = QtUtil::ToQString(folder);
		if (reimport)
			text += QObject::tr("\nRe-import: physics.json edits, dances, cameras and music are kept; files of the previous import that this one "
			                    "no longer writes are removed.");
		else if (foreign)
			text += QObject::tr("\nThis folder holds a model %1 that was not imported in Sandbox - it is left alone; choose another name.").arg(name);
		pFolder->setText(text);
		pImport->setEnabled(!foreign);
		// the suggestion at this scale, and why
		const QString sug = MmdImport::SuggestKind(info, s);
		QString why = info.kindReason.isEmpty() ? QString() : (sug == "character" ? info.kindReason
		              : QObject::tr("no humanoid skeleton (%1 standard MMD bones)").arg(info.humanoidBones));
		why = QObject::tr("suggested: %1%2").arg(pKind->itemText(std::max(0, pKind->findData(sug)))).arg(why.isEmpty() ? QString() : " - " + why);
		if (!preset.kind.isEmpty())
			why += QObject::tr("; the earlier import was %1").arg(pKind->itemText(std::max(0, pKind->findData(preset.kind))));
		pKindWhy->setText(why);
		pDrape->setEnabled(pKind->currentData().toString() != "stage");
	};
	QObject::connect(pScale, static_cast<void (QDoubleSpinBox::*)(double)>(&QDoubleSpinBox::valueChanged), &dlg, [&](double) { refresh(); });
	QObject::connect(pName, &QLineEdit::textChanged, &dlg, [&](const QString&) { refresh(); });
	QObject::connect(pKind, static_cast<void (QComboBox::*)(int)>(&QComboBox::currentIndexChanged), &dlg, [&](int) { refresh(); });
	refresh();
	if (dlg.exec() != QDialog::Accepted)
		return choice;
	choice.accepted = true;
	choice.options = preset;
	choice.options.forcedName = pName->text().trimmed().isEmpty() ? info.assetName : MmdImport::SanitizeName(pName->text());
	// untouched: the preset itself (a scale with more than 4 decimals from an earlier console import stays exact)
	choice.options.scale = pScale->value() == shownScale ? preset.scale : float(pScale->value());
	choice.options.flipV = pFlip->isChecked();
	choice.options.previewDrape = pDrape->isChecked() && pDrape->isEnabled();
	choice.options.kind = pKind->currentData().toString();
	return choice;
}

struct SMusicChoice
{
	bool    accepted = false;
	string  record;
	QString name;
	float   offset = 0.0f;
};

//! The options step of a music import: the MMD Model whose audio/ folder takes it, the name, the offset (frames, seconds
//! shown). Main thread.
SMusicChoice AskMusic(const QString& audioAbs, const string& dropFolder)
{
	SMusicChoice                              choice;
	const std::vector<MmdImport::SModelEntry> models = MmdImport::ListModels();
	if (models.empty())
		return choice;
	QDialog dlg;
	dlg.setWindowTitle(QObject::tr("Import MMD Music"));
	QVBoxLayout* pMain = new QVBoxLayout(&dlg);
	pMain->addWidget(new QLabel(QObject::tr("Music: %1").arg(QFileInfo(audioAbs).fileName())));
	QFormLayout* pForm = new QFormLayout();
	QComboBox*   pModel = new QComboBox();
	int          pre = 0;
	string       drop = PathUtil::ToUnixPath(dropFolder);
	for (const char* sub : { "/audio", "/anim" })
		if (drop.size() > strlen(sub) && !stricmp(drop.substr(drop.size() - strlen(sub)).c_str(), sub))
			drop = drop.substr(0, drop.size() - strlen(sub));
	for (size_t i = 0; i < models.size(); ++i)
	{
		pModel->addItem(QString("%1   (%2)").arg(models[i].name, QtUtil::ToQString(models[i].folder)));
		if (!drop.empty() && !stricmp(models[i].folder.c_str(), drop.c_str()))
			pre = int(i);
	}
	pModel->setCurrentIndex(pre);
	pModel->setToolTip(QObject::tr("The music is stored in the model's audio/ folder and listed in MMD Tool > Music."));
	pForm->addRow(QObject::tr("Model"), pModel);
	QLineEdit* pName = new QLineEdit(MmdImport::SanitizeName(QFileInfo(audioAbs).completeBaseName()));
	pName->setToolTip(QObject::tr("Music name (files audio/<name>.mmdmusic and audio/<name>.<ext>); ASCII letters, digits, _"));
	pForm->addRow(QObject::tr("Music name"), pName);
	QWidget*        pOffRow = new QWidget();
	QHBoxLayout*    pOffLay = new QHBoxLayout(pOffRow);
	pOffLay->setContentsMargins(0, 0, 0, 0);
	QDoubleSpinBox* pOffset = new QDoubleSpinBox();
	pOffset->setRange(-100000.0, 100000.0);
	pOffset->setDecimals(1);
	pOffset->setSingleStep(1.0);
	pOffset->setToolTip(QObject::tr("Dance frame at which the music starts (30 frames per second). Positive: the music starts later. "
	                                "The dance's readme or the web player that ships it usually names it."));
	QLabel* pSec = new QLabel();
	auto    showSec = [pSec](double f) { pSec->setText(QObject::tr("frames = %1 s").arg(f / 30.0, 0, 'f', 3)); };
	showSec(0.0);
	QObject::connect(pOffset, static_cast<void (QDoubleSpinBox::*)(double)>(&QDoubleSpinBox::valueChanged), pSec, showSec);
	pOffLay->addWidget(pOffset);
	pOffLay->addWidget(pSec);
	pForm->addRow(QObject::tr("Offset"), pOffRow);
	pMain->addLayout(pForm);
	QDialogButtonBox* pButtons = new QDialogButtonBox();
	pButtons->addButton(QObject::tr("Import"), QDialogButtonBox::AcceptRole);
	pButtons->addButton(QDialogButtonBox::Cancel);
	QObject::connect(pButtons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(pButtons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	pMain->addWidget(pButtons);
	if (dlg.exec() != QDialog::Accepted)
		return choice;
	choice.accepted = true;
	choice.record = models[size_t(pModel->currentIndex())].record;
	choice.name = MmdImport::SanitizeName(pName->text());
	choice.offset = float(pOffset->value());
	return choice;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------

class CMmdPmxImporter : public CAssetImporter
{
public:
	DECLARE_ASSET_IMPORTER_DESC(CMmdPmxImporter);

	virtual std::vector<string> GetFileExtensions() const override { return { "pmx", "pmd" }; } // PMD read by the same converter
	virtual std::vector<string> GetAssetTypes() const override     { return { MmdImport::kModelType }; }

private:
	virtual std::vector<string> GetAssetNames(const std::vector<string>&, CAssetImportContext& ctx) override
	{
		const QString pmx = QtUtil::ToQString(ctx.GetInputFilePath());
		const string  dropFolder = ctx.GetOutputDirectoryPath();
		// 1. what the file is (refused here when it is not a readable PMX: before any question)
		const MmdImport::SModelInfo info = MmdImport::InspectModel(pmx);
		if (!info.ok)
		{
			MmdImport::ReportFailure(FileOf(ctx), info.error);
			return {};
		}
		// 2. options: an earlier import of this model into that folder (re-import by drop) presets them, else the converter's
		//    defaults; the console's arguments override; the dialog shows them (not for the console unless dialog:1)
		MmdImport::SModelOptions o;
		MmdImport::PreviousImportFor(dropFolder, info.assetName, o);
		if (ctx.HasSharedData("mmd.modelname") && !ctx.GetSharedData("mmd.modelname").toString().isEmpty())
			o.forcedName = MmdImport::SanitizeName(ctx.GetSharedData("mmd.modelname").toString());
		if (ctx.HasSharedData("mmd.scale"))
			o.scale = ctx.GetSharedData("mmd.scale").toFloat();
		if (ctx.HasSharedData("mmd.flipv"))
			o.flipV = ctx.GetSharedData("mmd.flipv").toBool();
		if (ctx.HasSharedData("mmd.drape"))
			o.previewDrape = ctx.GetSharedData("mmd.drape").toBool();
		if (ctx.HasSharedData("mmd.kind"))
		{
			const QString k = ctx.GetSharedData("mmd.kind").toString().toLower();
			if (k != "character" && k != "prop" && k != "stage")
			{
				MmdImport::ReportFailure(FileOf(ctx), "kind must be character, prop or stage (got '" + k + "')");
				return {};
			}
			o.kind = k;
		}
		if (!(ctx.HasSharedData("mmd.nodialog") && ctx.GetSharedData("mmd.nodialog").toBool()))
		{
			const SModelChoice choice = ThreadingUtils::PostOnMainThread([info, dropFolder, o]() { return AskModelOptions(info, dropFolder, o); }).get();
			if (!choice.accepted)
			{
				CryLogAlways("[EditorMMD] import of %s cancelled", FileOf(ctx).toUtf8().constData());
				return {};
			}
			o = choice.options;
		}
		if (!(o.scale > 0.0f))
		{
			MmdImport::ReportFailure(FileOf(ctx), "the scale must be a positive number");
			return {};
		}
		if (o.kind.isEmpty())
			o.kind = MmdImport::SuggestKind(info, o.scale);
		CryLogAlways("[EditorMMD] import %s as %s: %s, scale %.9g, flip V %d", FileOf(ctx).toUtf8().constData(),
		             (o.forcedName.isEmpty() ? info.assetName : o.forcedName).toUtf8().constData(), o.kind.toUtf8().constData(), double(o.scale), int(o.flipV));
		// 3. the conversion
		auto pPlan = std::make_shared<MmdImport::SModelPlan>(MmdImport::PrepareModel(pmx, dropFolder, o, &info));
		if (!pPlan->ok)
		{
			MmdImport::ReportFailure(FileOf(ctx), pPlan->error);
			return {};
		}
		ctx.SetSharedPointer(kModelPlanKey, pPlan);
		return { pPlan->gameFolder + "/" + QtUtil::ToString(pPlan->name) + "." + MmdImport::kModelExt + ".cryasset" };
	}

	virtual std::vector<CAsset*> ImportAssets(const std::vector<string>&, CAssetImportContext& ctx) override
	{
		const auto* pPlan = static_cast<const MmdImport::SModelPlan*>(ctx.GetSharedPointer(kModelPlanKey));
		if (!pPlan)
			return {};
		QStringList                warnings, notes;
		const std::vector<CAsset*> assets = MmdImport::InstallModel(*pPlan, warnings, &notes);
		if (!assets.empty())
		{
			MmdImport::ReportWarnings(FileOf(ctx), warnings);
			MmdImport::ReportSuccess(QString("%1 imported to %2 (%3 assets, scale %4%5). Drag the MMD Model %1 into the viewport to place it.%6")
			                         .arg(pPlan->name, QtUtil::ToQString(pPlan->gameFolder)).arg(assets.size()).arg(double(pPlan->options.scale))
			                         .arg(pPlan->options.flipV ? ", V flipped" : "").arg(notes.isEmpty() ? QString() : " " + notes.join(" ")));
			if (pPlan->options.previewDrape)
				MmdImport::PreviewDrapeAfterImport(pPlan->gameFolder + "/" + QtUtil::ToString(pPlan->name) + "." + MmdImport::kModelExt);
		}
		return assets;
	}

	virtual void ReimportAsset(CAsset* pAsset) override
	{
		if (!pAsset || !pAsset->GetFilesCount())
			return;
		QString     error;
		QStringList warnings;
		const string record = pAsset->GetFile(0);
		MmdImport::ReimportModel(record, error, warnings);
		if (!error.isEmpty())
			MmdImport::ReportFailure(QtUtil::ToQString(record), error);
		else
			MmdImport::ReportWarnings(QtUtil::ToQString(record), warnings);
	}
};

// ---------------------------------------------------------------------------------------------------------------------

class CMmdVmdImporter : public CAssetImporter
{
public:
	DECLARE_ASSET_IMPORTER_DESC(CMmdVmdImporter);

	virtual std::vector<string> GetFileExtensions() const override { return { "vmd", "vpd" }; }
	virtual std::vector<string> GetAssetTypes() const override     { return { "Animation" }; }

private:
	virtual std::vector<string> GetAssetNames(const std::vector<string>&, CAssetImportContext& ctx) override
	{
		const QString vmd = QtUtil::ToQString(ctx.GetInputFilePath());
		// an empty / broken VMD is refused before anything is asked; a camera VMD becomes a camera motion, a light-only VMD
		// a light motion (a camera or dance VMD with light keys yields its light motion too)
		bool          camera = false, light = false;
		QString       found;
		const QString why = MmdImport::CheckVmd(vmd, &camera, &found, &light);
		if (!why.isEmpty())
		{
			MmdImport::ReportFailure(FileOf(ctx), why);
			return {};
		}
		STargetChoice choice;
		if (ctx.HasSharedData("mmd.target"))
		{
			choice.accepted = true;
			choice.record = QtUtil::ToString(ctx.GetSharedData("mmd.target").toString());
			choice.name = ctx.GetSharedData("mmd.name").toString();
			choice.loop = ctx.GetSharedData("mmd.loop").toBool();
		}
		else
		{
			const string dropFolder = ctx.GetOutputDirectoryPath();
			const bool   anyModel = ThreadingUtils::PostOnMainThread([]() { return !MmdImport::ListModels().empty(); }).get();
			if (!anyModel)
			{
				MmdImport::ReportFailure(FileOf(ctx), "no MMD Model in this project yet - import the PMX first (drag it onto the Asset Browser), then the dance");
				return {};
			}
			choice = ThreadingUtils::PostOnMainThread([vmd, dropFolder, camera, found, light]() { return AskTarget(vmd, dropFolder, camera, found, light); }).get();
			if (!choice.accepted)
			{
				CryLogAlways("[EditorMMD] import of %s cancelled", FileOf(ctx).toUtf8().constData());
				return {};
			}
		}
		auto pPlan = std::make_shared<MmdImport::SMotionPlan>(MmdImport::PrepareMotion(vmd, choice.record, choice.name, choice.loop, camera, light));
		if (!pPlan->ok)
		{
			MmdImport::ReportFailure(FileOf(ctx), pPlan->error);
			return {};
		}
		ctx.SetSharedPointer(kMotionPlanKey, pPlan);
		std::vector<string> names = { pPlan->modelFolder + "/anim/" + QtUtil::ToString(pPlan->name) +
		                              (light ? string(".") + MmdImport::kLightExt : camera ? string(".") + MmdImport::kCameraExt : string(".caf")) + ".cryasset" };
		if (pPlan->alsoLight)
			names.push_back(pPlan->modelFolder + "/anim/" + QtUtil::ToString(pPlan->name) + "." + MmdImport::kLightExt + ".cryasset");
		return names;
	}

	virtual std::vector<CAsset*> ImportAssets(const std::vector<string>&, CAssetImportContext& ctx) override
	{
		const auto* pPlan = static_cast<const MmdImport::SMotionPlan*>(ctx.GetSharedPointer(kMotionPlanKey));
		if (!pPlan)
			return {};
		QStringList                warnings;
		const std::vector<CAsset*> assets = MmdImport::InstallMotion(*pPlan, warnings);
		if (!assets.empty())
		{
			MmdImport::ReportWarnings(FileOf(ctx), warnings);
			const QString lightNote = pPlan->alsoLight ? QString(" Its light keys became the light motion %1 (anim/%1.mmdlight): MMD Tool > Light.").arg(pPlan->name) : QString();
			if (pPlan->light)
				MmdImport::ReportSuccess(QString("light %1 imported next to %2 (%3/anim/%1.mmdlight). Drop it on an MMD Model entity, or pick it in MMD Tool > Light; "
				                                 "it drives the level's sun while the dance plays.").arg(pPlan->name, pPlan->modelName, QtUtil::ToQString(pPlan->modelFolder)));
			else if (pPlan->camera)
				MmdImport::ReportSuccess(QString("camera %1 baked for %2 (%3/anim/%1.mmdcam). Drop it on the MMD Model entity, or pick it in MMD Tool > Camera, "
				                                 "then Look through MMD Camera.").arg(pPlan->name, pPlan->modelName, QtUtil::ToQString(pPlan->modelFolder)) + lightNote);
			else if (MmdImport::IsPoseFile(pPlan->vmd))
				MmdImport::ReportSuccess(QString("pose %1 baked for %2 (%3/anim/%1.caf). Drop it on the MMD Model entity, or pick it in MMD Tool > Dance.")
				                         .arg(pPlan->name, pPlan->modelName, QtUtil::ToQString(pPlan->modelFolder)));
			else
				MmdImport::ReportSuccess(QString("%1 baked for %2 (%3/anim/%1.caf). Drop it on the MMD Model entity, or pick it as its Motion.")
				                         .arg(pPlan->name, pPlan->modelName, QtUtil::ToQString(pPlan->modelFolder)) + lightNote);
		}
		return assets;
	}
};

// ---------------------------------------------------------------------------------------------------------------------

//! Audio files -> MMD Music. One importer for every audio extension, one asset type.
class CMmdMusicImporter : public CAssetImporter
{
public:
	DECLARE_ASSET_IMPORTER_DESC(CMmdMusicImporter);

	virtual std::vector<string> GetFileExtensions() const override { return MmdImport::MusicExtensions(); }
	virtual std::vector<string> GetAssetTypes() const override     { return { MmdImport::kMusicType }; }

private:
	virtual std::vector<string> GetAssetNames(const std::vector<string>&, CAssetImportContext& ctx) override
	{
		const QString audio = QtUtil::ToQString(ctx.GetInputFilePath());
		SMusicChoice  choice;
		if (ctx.HasSharedData("mmd.target"))
		{
			choice.accepted = true;
			choice.record = QtUtil::ToString(ctx.GetSharedData("mmd.target").toString());
			choice.name = ctx.GetSharedData("mmd.name").toString();
			choice.offset = ctx.HasSharedData("mmd.offset") ? ctx.GetSharedData("mmd.offset").toFloat() : 0.0f;
		}
		else
		{
			const string dropFolder = ctx.GetOutputDirectoryPath();
			const bool   anyModel = ThreadingUtils::PostOnMainThread([]() { return !MmdImport::ListModels().empty(); }).get();
			if (!anyModel)
			{
				MmdImport::ReportFailure(FileOf(ctx), "no MMD Model in this project yet - import the PMX first, then its dance and music");
				return {};
			}
			choice = ThreadingUtils::PostOnMainThread([audio, dropFolder]() { return AskMusic(audio, dropFolder); }).get();
			if (!choice.accepted)
			{
				CryLogAlways("[EditorMMD] import of %s cancelled", FileOf(ctx).toUtf8().constData());
				return {};
			}
		}
		auto pPlan = std::make_shared<MmdImport::SMusicPlan>(MmdImport::PrepareMusic(audio, choice.record, choice.name, choice.offset));
		if (!pPlan->ok)
		{
			MmdImport::ReportFailure(FileOf(ctx), pPlan->error);
			return {};
		}
		ctx.SetSharedPointer(kMusicPlanKey, pPlan);
		return { pPlan->modelFolder + "/audio/" + QtUtil::ToString(pPlan->name) + "." + MmdImport::kMusicExt + ".cryasset" };
	}

	virtual std::vector<CAsset*> ImportAssets(const std::vector<string>&, CAssetImportContext& ctx) override
	{
		const auto* pPlan = static_cast<const MmdImport::SMusicPlan*>(ctx.GetSharedPointer(kMusicPlanKey));
		if (!pPlan)
			return {};
		QStringList                warnings;
		const std::vector<CAsset*> assets = MmdImport::InstallMusic(*pPlan, warnings);
		if (!assets.empty())
		{
			MmdImport::ReportWarnings(FileOf(ctx), warnings);
			MmdImport::ReportSuccess(QString("music %1 (%2, %3 s) imported for %4 (%5/audio). Drop it on the MMD Model entity, or pick it in MMD Tool > Music; "
			                                 "offset %6 frames.").arg(pPlan->name, pPlan->format).arg(double(pPlan->seconds), 0, 'f', 1)
			                         .arg(pPlan->modelName, QtUtil::ToQString(pPlan->modelFolder)).arg(double(pPlan->offsetFrames)));
		}
		return assets;
	}
};

REGISTER_ASSET_IMPORTER(CMmdPmxImporter)
REGISTER_ASSET_IMPORTER(CMmdMusicImporter)
REGISTER_ASSET_IMPORTER(CMmdVmdImporter)

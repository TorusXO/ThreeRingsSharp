#include <QtWidgets>
#include <QProcess>
#include <QSaveFile>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QtEndian>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>
#include <functional>
#include <memory>

struct Step { QString title, program; QStringList arguments; int maximumExit = 0; };
struct SceneIdentity { QString id, title, method; };

// Process boundaries isolate old IKVM/.NET and current Java formats from Qt.
// No parsing/exporting code from the working legacy backend is modified.
class Studio : public QMainWindow {
    QLineEdit *game, *blender, *java, *archive, *output, *globals, *colorNode, *ueCharacter;
    QTabWidget *tabs;
    QString localBoneMap;
    QListWidget *levels, *skies, *models, *animations;
    QTreeWidget *modelHierarchy, *modelProperties;
    QComboBox *modelVariant;
    QCheckBox *glb;
    QLabel *modelSummary;
    QFormLayout *modelChoices;
    QGroupBox *modelChoicesBox = nullptr;
    QMap<QString,QComboBox*> modelChoiceEditors;
    QPlainTextEdit *log;
    QLabel *status;
    QPushButton *cancel, *openResult;
    QList<QAbstractButton*> exportButtons;
    QCheckBox *ueNames, *fbx;
    QProgressBar *progress;
    QProcess process;
    QProcess *inspectProcess = nullptr;
    QProcess *modelScan = nullptr;
    bool mappedAnimations = false;
    QSet<QString> legacyClips;
    std::unique_ptr<QTemporaryDir> legacyWorkspace;
    QProcess *previewProcess = nullptr;
    QWidget *previewHost = nullptr;
    QLabel *previewPlaceholder = nullptr;
    QLabel *animationPreview = nullptr;
    QLabel *activePreview = nullptr, *activePreviewState = nullptr;
    QProcess *catalogProcess = nullptr;
    QLineEdit *animationFilter = nullptr;
    QLabel *animationModel = nullptr;
    QPushButton *animationExportButton = nullptr, *animationPlay = nullptr;
    QAction *exportSingleAction = nullptr;
    QString catalogModel, requestedPreviewClip;
    QCheckBox *attachModel = nullptr;
    QTimer *previewPollTimer = nullptr;
    QImage previewImage;
    QList<Step> pending;
    Step active;
    QFile logFile;
    QString resultPath, ueResultPath, bundlePath, mode, selectedOutput, stagingPath, exportPrefix, previousPrefix, currentSource;
    QString previewControlPath, previewStatusPath, previewFrameBase, previewFramePath;
    QString previewRequestName, previewStage, previewDetail;
    QString lastPreviewLoggedStage;
    quint64 previewRequestId = 0;
    qint64 previewRendererMs = 0;
    bool previewClosing = false;
    QElapsedTimer previewElapsed;
    QDateTime previewFrameModified;
    QString batchModelVariant;
    QString batchUeFbxClips;
    QString batchAnimationClip, batchAnimationModel;
    QString selectedAnimationClip;
    bool selectedAnimationAttached = false;
    bool exportSelectedAnimationRequested = false;
    bool animationPreviewActive = false;
    SceneIdentity currentScene;
    QHash<QString,QString> sceneNames,sceneFingerprints;
    bool batch = false, busy = false, cancelled = false, openModelInBlender = false;
    QSettings settings;
    QJsonObject defaults;

    QString bundledBlender() const {return QDir(QCoreApplication::applicationDirPath()).filePath("tools/blender/blender.exe");}
    QString bundledJava() const {return QDir(QCoreApplication::applicationDirPath()).filePath("runtime/bin/java.exe");}
    QString blenderExecutable() const {return blender->text().isEmpty()?bundledBlender():blender->text();}
    QString javaExecutable() const {
        if(!java->text().isEmpty())return java->text();
        if(QFileInfo(bundledJava()).isFile())return bundledJava();
        return QDir(game->text()).filePath("java_vm/bin/java.exe");
    }
    static void removeFileIfSet(const QString &path) {
        if(!path.isEmpty())QFile::remove(path);
    }
    static void clearFormRows(QFormLayout *form) {
        while(form->count()>0){
            auto item=form->takeAt(0);
            if(item&&item->widget())item->widget()->deleteLater();
            delete item;
        }
    }

    QLineEdit *pathRow(QFormLayout *form, const QString &title, const QString &key,
                      bool directory, const QString &fallback = {}) {
        auto row = new QWidget;
        auto layout = new QHBoxLayout(row); layout->setContentsMargins(0,0,0,0);
        auto edit = new QLineEdit(settings.value(key, defaults.value(key).toString(fallback)).toString());
        auto browse = new QPushButton("Browse…");
        layout->addWidget(edit); layout->addWidget(browse);
        form->addRow(title, row);
        connect(browse, &QPushButton::clicked, this, [=]{
            QString selected = directory ? QFileDialog::getExistingDirectory(this,title,edit->text())
                : QFileDialog::getOpenFileName(this,title,edit->text());
            if(!selected.isEmpty()) {
                edit->setText(QDir::toNativeSeparators(selected));
                settings.setValue(key,edit->text());
            }
        });
        connect(edit, &QLineEdit::editingFinished, this, [=]{settings.setValue(key,edit->text());});
        return edit;
    }
    void append(const QString &text) {
        log->moveCursor(QTextCursor::End); log->insertPlainText(text);
        log->ensureCursorVisible();
        if(logFile.isOpen()){logFile.write(text.toUtf8()); logFile.flush();}
    }
    void setExportButtonsEnabled(bool enabled) {
        for(auto button:exportButtons)button->setEnabled(enabled);
        updateAnimationControls();
    }
    void reportAnimationMessage(const QString &message) {
        status->setText(message);
        append("[Animations] "+message+"\n");
    }
    static bool replaceFile(const QString &source,const QString &destination,QString &error) {
        QFile input(source);
        if(!input.open(QIODevice::ReadOnly)){error="Cannot read "+source+": "+input.errorString();return false;}
        if(!QDir().mkpath(QFileInfo(destination).absolutePath())){error="Cannot create output directory for "+destination;return false;}
        QSaveFile output(destination);
        if(!output.open(QIODevice::WriteOnly)){error="Cannot replace "+destination+": "+output.errorString();return false;}
        while(!input.atEnd()){
            QByteArray chunk=input.read(1024*1024);
            if(chunk.isEmpty()||output.write(chunk)!=chunk.size()){
                output.cancelWriting();error="Copy failed for "+destination;return false;
            }
        }
        if(!output.commit()){error="Could not finish replacing "+destination+": "+output.errorString();return false;}
        return true;
    }
    void clearStage() {
        if(stagingPath.isEmpty())return;
        // The stage is an app-generated UUID child of the selected export folder.
        const QString parent=QFileInfo(stagingPath).absoluteDir().canonicalPath();
        if(parent==QDir(selectedOutput).canonicalPath() && QFileInfo(stagingPath).fileName().startsWith(".trs-stage-"))
            QDir(stagingPath).removeRecursively();
        stagingPath.clear();
    }
    void loadSceneCatalog() {
        auto read=[this](const QString &file,QHash<QString,QString> &target){
            QFile input(backend(file));
            if(!input.open(QIODevice::ReadOnly))return;
            while(!input.atEnd()){
                const QString row=QString::fromUtf8(input.readLine()).trimmed();
                if(row.startsWith('#'))continue;
                const int tab=row.indexOf('\t');
                if(tab>0)target.insert(row.left(tab),row.mid(tab+1));
            }
        };
        read("scene-names.tsv",sceneNames);
        read("scene-fingerprints.tsv",sceneFingerprints);
    }
    SceneIdentity identifyScene(const QString &source) const {
        const QString base=QFileInfo(source).completeBaseName();
        QString id,method;
        if(sceneNames.contains(base)){id=base;method="archive filename";}
        else {
            QFile input(source);
            if(input.open(QIODevice::ReadOnly)){
                QCryptographicHash hash(QCryptographicHash::Sha256);
                if(hash.addData(&input)){
                    const QString sha=QString::fromLatin1(hash.result().toHex());
                    id=sceneFingerprints.value(sha);if(!id.isEmpty())method="archive content match";
                }
            }
        }
        return {id,sceneNames.value(id),method};
    }
    static QString exportSlug(QString name, qsizetype maximum) {
        name = name.toLower().replace(QRegularExpression("[^a-z0-9]+"), "-").left(maximum);
        while (name.endsWith('-')) name.chop(1);
        return name;
    }
    static QString modelExportTitle(const QString &source, const QString &resourceRoot = {}) {
        const QFileInfo model(source);
        QStringList folders{model.dir().dirName()};
        if (!resourceRoot.isEmpty()) {
            QString relative = QDir(resourceRoot).relativeFilePath(model.absoluteFilePath());
            const QString monsterRoot = "character/npc/monster/";
            if (relative.startsWith(monsterRoot, Qt::CaseInsensitive)) relative.remove(0, monsterRoot.size());
            if (!QDir::isAbsolutePath(relative) && !relative.startsWith("../")) {
                QStringList segments = relative.split('/', Qt::SkipEmptyParts);
                if (!segments.isEmpty()) segments.removeLast();
                if (!segments.isEmpty()) folders = segments.mid(qMax<qsizetype>(0, segments.size() - 2));
            }
        }
        const QString file = exportSlug(model.completeBaseName(), 32);
        const qsizetype folderBudget = file.isEmpty() ? 48 : 47 - file.size();
        QString folder = exportSlug(folders.last(), folderBudget);
        if (folders.size() > 1 && folder.size() + 1 < folderBudget) {
            const QString parent = exportSlug(folders.first(), folderBudget - folder.size() - 1);
            if (!parent.isEmpty()) folder = folder.isEmpty() ? parent : parent + "-" + folder;
        }
        if (folder.isEmpty()) return file;
        return file.isEmpty() ? folder : folder + "-" + file;
    }
    static QString prefixFor(const QString &kind,const QString &source,const QString &gamePath,const QString &displayTitle={}) {
        const QString identity=kind=="animation"?QFileInfo(gamePath).absoluteFilePath()+(source.isEmpty()?QString():"|"+source):QFileInfo(source).absoluteFilePath();
        QString slug=kind=="animation"?(displayTitle.isEmpty()?"knight-animations":displayTitle.toLower()):displayTitle.isEmpty()?QFileInfo(source).completeBaseName().toLower():displayTitle.toLower();
        if(kind=="skybox")slug=QFileInfo(source).dir().dirName().toLower()+"-"+slug;
        slug=exportSlug(slug,48);
        if(slug.isEmpty())slug="source";
        const QString hash=QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(),QCryptographicHash::Sha256).toHex().left(10));
        const QString prefix = kind == "legacy" ? QString() : kind + "-";
        return prefix+slug+"-"+hash;
    }
    QString publishedName(const QString &relative) const {
        const QString file=QFileInfo(relative).fileName();
        if(file.startsWith("trs-texture-") && file.endsWith(".png"))return file;
        if(file=="UE-Retargeted.blend")return exportPrefix+".ue.blend";
        if(file.endsWith(".blend",Qt::CaseInsensitive))return exportPrefix+".blend";
        if(file.endsWith(".glb",Qt::CaseInsensitive))return exportPrefix+".glb";
        if(relative.startsWith("ue-fbx/"))return exportPrefix+".ue."+file;
        if(relative.startsWith("fbx/"))return exportPrefix+"."+file;
        return exportPrefix+"."+file;
    }
    void cleanPreviousPrefix() {
        if(previousPrefix.isEmpty()||previousPrefix==exportPrefix)return;
        QFile oldManifest(QDir(selectedOutput).filePath(previousPrefix+".manifest.json"));
        if(oldManifest.open(QIODevice::ReadOnly)){
            const QJsonArray files=QJsonDocument::fromJson(oldManifest.readAll()).array();oldManifest.close();
            for(const QJsonValue &value:files){
                const QString file=value.toString();
                if(file.startsWith(previousPrefix+".") && !file.contains("..") && !QDir::isAbsolutePath(file))
                    QFile::remove(QDir(selectedOutput).filePath(file));
            }
            QFile::remove(oldManifest.fileName());
        }
        QFile oldLog(QDir(selectedOutput).filePath(previousPrefix+".export.log"));
        if(oldLog.open(QIODevice::ReadOnly)){
            const QByteArray header=oldLog.read(4096);oldLog.close();
            if(header.contains("Source: "+currentSource.toUtf8()+"\n")){
                QFile::remove(oldLog.fileName());
                QFile::remove(QDir(selectedOutput).filePath(previousPrefix+".last-failed-report.json"));
            }
        }
    }
    void cleanMatchingLegacyScene() {
        if(mode=="animation" || mode=="local")return;
        QFile oldBundle(QDir(selectedOutput).filePath("scene.json"));
        if(!oldBundle.open(QIODevice::ReadOnly))return;
        const QString source=QJsonDocument::fromJson(oldBundle.readAll()).object().value("source").toString();
        oldBundle.close();
        auto normalized=[](QString path){return QDir::cleanPath(path.replace('\\','/'));};
        if(source.isEmpty() || normalized(source).compare(normalized(currentSource),Qt::CaseInsensitive)!=0)return;
        for(const QString &file:QStringList{"scene.json","scene-report.json","blender-scene-validation.json","Level.blend","Skybox.blend","export.log","export-manifest.json"})
            QFile::remove(QDir(selectedOutput).filePath(file));
        QDir textures(QDir(selectedOutput).filePath("textures"));
        for(const QString &file:textures.entryList({"recolored_*.png"},QDir::Files))textures.remove(file);
        QDir(selectedOutput).rmdir("textures");
        append("Removed older generic scene files for this source.\n");
    }
    bool publish(QString &error) {
        if(stagingPath.isEmpty()){error="Export staging location is missing.";return false;}
        QStringList files;
        QDirIterator it(stagingPath,QDir::Files,QDirIterator::Subdirectories);
        while(it.hasNext()){it.next();files<<QDir(stagingPath).relativeFilePath(it.filePath());}
        std::sort(files.begin(),files.end(),[](const QString &a,const QString &b){
            const bool blendA=a.endsWith(".blend",Qt::CaseInsensitive),blendB=b.endsWith(".blend",Qt::CaseInsensitive);
            return blendA==blendB?a<b:!blendA;
        });
        if(files.isEmpty()){error="Exporter produced no files.";return false;}
        QStringList oldFiles;
        const QString manifestPath=QDir(selectedOutput).filePath(exportPrefix+".manifest.json");
        QFile manifest(manifestPath);
        if(manifest.open(QIODevice::ReadOnly)){
            for(const auto &entry:QJsonDocument::fromJson(manifest.readAll()).array())oldFiles<<entry.toString();
            manifest.close();
        }
        QStringList published;
        for(const QString &relative:files){
            const QString name=publishedName(relative);
            if(!replaceFile(QDir(stagingPath).filePath(relative),QDir(selectedOutput).filePath(name),error))return false;
            published<<name;
        }
        for(const QString &old:oldFiles)if(!published.contains(old) && old.startsWith(exportPrefix+".") && !old.contains("..") && !QDir::isAbsolutePath(old)){
            const QString target=QDir(selectedOutput).filePath(old);
            if(QFileInfo(target).isFile() && !QFile::remove(target))append("Could not remove stale export file: "+target+"\n");
        }
        QFile::remove(QDir(selectedOutput).filePath(exportPrefix+".last-failed-report.json"));
        QJsonArray entries;for(const QString &name:published)entries.append(name);
        QSaveFile newManifest(manifestPath);
        if(!newManifest.open(QIODevice::WriteOnly) || newManifest.write(QJsonDocument(entries).toJson())<0 || !newManifest.commit()){
            error="Could not update the export manifest.";return false;
        }
        cleanMatchingLegacyScene();
        cleanPreviousPrefix();
        resultPath=QDir(selectedOutput).filePath(exportPrefix+(mode=="recipes"?".recipes.json":".blend"));
        if(!ueResultPath.isEmpty())ueResultPath=QDir(selectedOutput).filePath(exportPrefix+".ue.blend");
        bundlePath=QDir(selectedOutput).filePath(exportPrefix+"."+(mode=="recipes"?"recipes.json":mode=="animation"?"knight-animations.json":"scene.json"));
        append(QString("Updated %1 named export files in %2\n").arg(published.size()).arg(selectedOutput));
        return true;
    }
    void finish(bool success, const QString &message) {
        if(!busy) return;
        if(!success && !stagingPath.isEmpty()){
            QString reportName=mode=="animation"?"export-report.json":"scene-report.json";
            QString report=QDir(stagingPath).filePath(reportName),error;
            if(QFileInfo::exists(report))replaceFile(report,QDir(selectedOutput).filePath(exportPrefix+".last-failed-report.json"),error);
            append("Previous completed export files remain available.\n");
        }
        append("\n"+message+"\n"); pending.clear(); busy=false;
        status->setText(message); setExportButtonsEnabled(true); cancel->setEnabled(false);
        tabs->setEnabled(true); progress->setRange(0,1); progress->setValue(success?1:0);progress->setFormat("%p%");
        openResult->setEnabled(success); logFile.close();
        clearStage();
        legacyWorkspace.reset();
        if(openModelInBlender){
            openModelInBlender=false;
            if(success && (mode=="model" || mode=="local") && !QProcess::startDetached(mode=="local" ? localBlenderExecutable() : blenderExecutable(),{resultPath}))
                status->setText("Model exported, but Blender could not open it: "+resultPath);
        }
        if(batch) QTimer::singleShot(0,qApp,[success]{QCoreApplication::exit(success?0:1);});
    }
    void next() {
        if(cancelled){finish(false,"Cancelled. The selected folder remains available for retry.");return;}
        if(pending.isEmpty()) {
            if(!QFileInfo::exists(resultPath)){finish(false,mode=="recipes"?"Backend exited without recipes.json.":"Backend exited without the expected .blend file.");return;}
            if(mode=="recipes"){
                QString error;
                if(!publish(error)){finish(false,"Recipe export could not replace the selected files: "+error);return;}
                finish(true,"Export complete — "+resultPath);return;
            }
            if(!ueResultPath.isEmpty()&&!QFileInfo::exists(ueResultPath)){
                finish(false,"Retargeting exited without the expected UE .blend file.");return;
            }
            QFile report(QFileInfo(bundlePath).dir().filePath(mode=="animation"?"export-report.json":"scene-report.json"));
            int warnings = 0;
            if(report.open(QIODevice::ReadOnly)) {
                auto doc=QJsonDocument::fromJson(report.readAll()).object();
                warnings=doc.value(mode=="animation"?"skipped":"issues").toArray().size();
                report.close();
            }
            if(selectedAnimationAttached){
                QFile modelReport(QDir(stagingPath).filePath("model/scene-report.json"));
                if(modelReport.open(QIODevice::ReadOnly))
                    warnings+=QJsonDocument::fromJson(modelReport.readAll()).object().value("issues").toArray().size();
            }
            QString error;
            if(!publish(error)){finish(false,"Export could not replace the selected files: "+error);return;}
            QString message=QString("Export complete — %1 reported limitations. %2").arg(warnings).arg(resultPath);
            if (mode == "model") message = "Static model exported without rig or animation. " + message;
            if(!ueResultPath.isEmpty())message+="\nUE retarget: "+ueResultPath;
            finish(true,message);return;
        }
        active=pending.takeFirst();status->setText(active.title);
        append("\n=== "+active.title+" ===\n");
        // Each argument is passed directly, never interpreted by a shell.
        process.setProgram(active.program); process.setArguments(active.arguments);
        process.setWorkingDirectory(QCoreApplication::applicationDirPath());process.start();
    }
    QString backend(const QString &file) const {
        return QDir(QCoreApplication::applicationDirPath()).filePath("backend/"+file);
    }
    QString selection(QListWidget *list) const {
        return list->currentItem()&&!list->currentItem()->isHidden()?list->currentItem()->data(Qt::UserRole).toString():QString();
    }
    void populate(QListWidget *list, const QString &directory, bool sky) {
        list->clear();
        QDirIterator it(directory,QDir::Files,QDirIterator::Subdirectories);
        const QDir root(directory);
        while(it.hasNext()) {
            auto path=it.next(); auto file=it.fileInfo();
            if(sky ? file.suffix().compare("dat",Qt::CaseInsensitive)!=0 :
                (!file.suffix().isEmpty() && file.suffix().compare("dat",Qt::CaseInsensitive)!=0)) continue;
            QString label=root.relativeFilePath(path);
            if(!sky){const SceneIdentity identity=identifyScene(path);
                if(!identity.title.isEmpty())label=identity.title+" ["+identity.id+"] — "+label;}
            auto item=new QListWidgetItem(label,list);item->setData(Qt::UserRole,path);
        }
        list->sortItems();
        status->setText(QString("%1 files found. Select a source to export.").arg(list->count()));
    }
    QWidget *sourcePage(const QString &help, QListWidget *&list, bool sky) {
        auto page=new QWidget;auto layout=new QVBoxLayout(page);
        layout->setContentsMargins(6,6,6,6);layout->setSpacing(4);
        auto filter=new QLineEdit;filter->setPlaceholderText("Filter by file or level name…");layout->addWidget(filter);
        list=new QListWidget;layout->addWidget(list,1);
        auto reload=new QPushButton(sky?"Scan game skyboxes":"Scan archive folder");layout->addWidget(reload);
        auto target=list;
        connect(reload,&QPushButton::clicked,this,[=]{populate(target,sky?QDir(game->text()).filePath("rsrc/world/skybox"):archive->text(),sky);});
        connect(filter,&QLineEdit::textChanged,this,[target](const QString &s){for(int i=0;i<target->count();i++)target->item(i)->setHidden(!target->item(i)->text().contains(s,Qt::CaseInsensitive));});
        auto choose=new QPushButton("Choose source file…");layout->addWidget(choose);
        auto label=new QLabel(help);label->setWordWrap(true);layout->addWidget(label);
        connect(choose,&QPushButton::clicked,this,[=]{
            auto path=QFileDialog::getOpenFileName(this,"Select source",sky?QDir(game->text()).filePath("rsrc/world/skybox"):archive->text());
            if(!path.isEmpty()){
                QString label=QFileInfo(path).fileName();
                if(!sky){const SceneIdentity identity=identifyScene(path);
                    if(!identity.title.isEmpty())label=identity.title+" ["+identity.id+"] — "+label;}
                auto item=new QListWidgetItem(label,target);item->setData(Qt::UserRole,path);target->setCurrentItem(item);
            }
        });return page;
    }
    void addModelNode(QTreeWidgetItem *parent,const QJsonObject &part) {
        auto item=new QTreeWidgetItem(parent);
        item->setText(0,part.value("label").toString());
        item->setText(1,part.value("kind").toString());
        if(part.contains("vertices"))item->setText(2,QString::number(part.value("vertices").toInt()));
        for(const QJsonValue &child:part.value("children").toArray())addModelNode(item,child.toObject());
    }
    void showModelInfo(const QJsonObject &info) {
        modelHierarchy->clear();modelProperties->clear();modelChoiceEditors.clear();
        clearFormRows(modelChoices);
        modelSummary->setText(QString("%1  ·  %2 bytes\n%3")
            .arg(info.value("implementation").toString()).arg(info.value("bytes").toInteger())
            .arg(info.value("relativePath").toString()));
        if (info.value("articulated").toBool())
            modelSummary->setText(modelSummary->text() + "\nModels exports static geometry only. Check Animations for clip support.");
        for(const QJsonValue &part:info.value("hierarchy").toArray()){
            auto root=new QTreeWidgetItem(modelHierarchy);
            const QJsonObject object=part.toObject();
            root->setText(0,object.value("label").toString());root->setText(1,object.value("kind").toString());
            if(object.contains("vertices"))root->setText(2,QString::number(object.value("vertices").toInt()));
            for(const QJsonValue &child:object.value("children").toArray())addModelNode(root,child.toObject());
        }
        modelHierarchy->expandToDepth(1);
        modelVariant->clear();modelVariant->addItem("Model default",QString());
        const QString selected=info.value("selectedVariant").toString();
        int selectedIndex=0;
        for(const QJsonValue &value:info.value("variants").toArray()){
            const QString variant=value.toString();modelVariant->addItem(variant,variant);
            if(variant==selected)selectedIndex=modelVariant->count()-1;
        }
        if(modelVariant->count()>1&&selectedIndex==0&&!selected.isEmpty())selectedIndex=1;
        modelVariant->setCurrentIndex(selectedIndex);
        modelVariant->setEnabled(modelVariant->count()>1);
        for(const QJsonValue &value:info.value("parameters").toArray()){
            const QJsonObject parameter=value.toObject();
            const QString name=parameter.value("name").toString(),kind=parameter.value("kind").toString();
            const QJsonArray options=parameter.value("options").toArray();
            auto row=new QTreeWidgetItem(modelProperties,{name,kind,QString::number(options.size())});
            for(const QJsonValue &choice:options)new QTreeWidgetItem(row,{choice.toString(),"option",""});
            if(kind=="Choice"&&name!="Model"&&!options.isEmpty()){
                auto editor=new QComboBox;editor->addItem("Model default",QString());
                for(const QJsonValue &choice:options)editor->addItem(choice.toString(),choice.toString());
                modelChoices->addRow(name,editor);modelChoiceEditors.insert(name,editor);
            }
        }
        modelChoicesBox->setVisible(!modelChoiceEditors.isEmpty());
    }
    void inspectModel(const QString &source) {
        if(inspectProcess){inspectProcess->kill();inspectProcess->deleteLater();inspectProcess=nullptr;}
        modelHierarchy->clear();modelProperties->clear();modelVariant->clear();modelVariant->setEnabled(false);
        modelChoiceEditors.clear();
        clearFormRows(modelChoices);
        modelChoicesBox->hide();
        modelSummary->setText(source.isEmpty()?"Choose a model .dat file.":"Reading model structure…");
        if(source.isEmpty())return;
        const QString runtime=javaExecutable();
        if(!QFileInfo(runtime).isFile()||!QFileInfo(backend("trs-export.jar")).isFile()){
            modelSummary->setText("Packaged Java runtime or model inspector is missing.");return;
        }
        auto inspect=new QProcess(this);inspectProcess=inspect;
        inspect->setProcessChannelMode(QProcess::MergedChannels);
        inspect->setProgram(runtime);
        inspect->setArguments({"-Xshare:off","-cp",backend("trs-export.jar")+QDir::listSeparator()+QDir(game->text()).filePath("code/*"),
            "ModelInspect",QDir(game->text()).filePath("rsrc"),source});
        connect(inspect,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[this,inspect,source](int code,QProcess::ExitStatus state){
            const QByteArray output=inspect->readAllStandardOutput();
            if(inspectProcess!=inspect){inspect->deleteLater();return;}
            inspectProcess=nullptr;inspect->deleteLater();
            const QByteArray marker="TRS_MODEL_INSPECT:";
            const int start=output.lastIndexOf(marker);
            if(code||state!=QProcess::NormalExit||start<0){modelSummary->setText("Could not inspect this model. "+QString::fromLocal8Bit(output.right(240)).trimmed());return;}
            const QByteArray json=output.mid(start+marker.size()).split('\n').first().trimmed();
            QJsonParseError error;const QJsonDocument document=QJsonDocument::fromJson(json,&error);
            if(error.error!=QJsonParseError::NoError){modelSummary->setText("Model inspection returned invalid data: "+error.errorString());return;}
            if(selection(models)==source)showModelInfo(document.object());
        });
        inspect->start();
    }
    void clearPreviewWindow() {
        previewImage=QImage();previewFrameModified=QDateTime();
        if(activePreview){activePreview->setPixmap(QPixmap());activePreview->setText("Preview closed.");}
    }
    void updatePreviewImage() {
        if(previewImage.isNull()||!activePreview)return;
        const QSize size=activePreview->contentsRect().size();
        if(size.width()<1||size.height()<1)return;
        activePreview->setPixmap(QPixmap::fromImage(previewImage).scaled(size,Qt::KeepAspectRatio,Qt::FastTransformation));
    }
    void pollPreviewFrame() {
        if(previewFramePath.isEmpty()||!activePreview)return;
        QFileInfo info(previewFramePath);
        if(!info.isFile()||info.lastModified()==previewFrameModified)return;
        QImage frame;
        if(animationPreviewActive){
            QFile file(previewFramePath);
            if(!file.open(QIODevice::ReadOnly))return;
            const QByteArray bytes=file.readAll();
            if(bytes.size()<12||bytes.left(4)!="TRS4")return;
            const int width=int(qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(bytes.constData()+4)));
            const int height=int(qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(bytes.constData()+8)));
            if(width<1||height<1||width>4096||height>4096||bytes.size()!=12+width*height*4)return;
            frame=QImage(reinterpret_cast<const uchar*>(bytes.constData()+12),width,height,width*4,QImage::Format_ARGB32).copy();
        }else frame=QImage(previewFramePath);
        if(frame.isNull())return;
        previewImage=frame;previewFrameModified=info.lastModified();
        activePreview->setText(QString());
        updatePreviewImage();
    }
    void stopPreview() {
        if(!previewProcess){clearPreviewWindow();removeFileIfSet(previewControlPath);removeFileIfSet(previewStatusPath);removeFileIfSet(previewFramePath);previewControlPath.clear();previewStatusPath.clear();previewFramePath.clear();if(progress&&!busy){progress->setRange(0,1);progress->setValue(0);progress->setFormat("%p%");}return;}
        previewClosing=true;
        status->setText("Closing SpiralView preview…");
        previewProcess->terminate();
        QTimer::singleShot(1500,previewProcess,[process=previewProcess]{if(process->state()!=QProcess::NotRunning)process->kill();});
    }
    bool writePreviewControl(const QString &source,const QString &clip={}) {
        if(previewControlPath.isEmpty())return false;
        const quint64 nextId=previewRequestId+1;
        QSaveFile file(previewControlPath);
        const QString key = !clip.isEmpty() && mappedAnimations ? "mapped:" + clip : clip;
        const QByteArray request=QByteArray::number(nextId)+'\n'+source.toUtf8()+'\n'+key.toUtf8()+'\n';
        if(!file.open(QIODevice::WriteOnly|QIODevice::Text)||file.write(request)!=request.size()||!file.commit())return false;
        removeFileIfSet(previewFramePath);
        previewRequestId=nextId;
        previewFramePath=previewFrameBase+"-"+QString::number(nextId)+(clip.isEmpty()?".png":".raw");
        previewImage=QImage();previewFrameModified=QDateTime();
        if(activePreview){activePreview->setPixmap(QPixmap());activePreview->setText("Loading "+(clip.isEmpty()?QFileInfo(source).fileName():clip)+"…");}
        previewRequestName=clip.isEmpty()?QFileInfo(source).fileName():clip;
        previewStage="QUEUED";previewDetail="Waiting for renderer";previewRendererMs=0;previewElapsed.start();lastPreviewLoggedStage.clear();
        if(progress&&!busy){progress->setRange(0,100);progress->setValue(10);progress->setFormat(animationPreviewActive?"Animation preview loading — %p%":"Model preview loading — %p%");}
        if(previewPollTimer){previewPollTimer->setInterval(clip.isEmpty()?150:16);previewPollTimer->start();}
        updatePreviewFeedback();
        return true;
    }
    void updatePreviewFeedback() {
        if(!previewElapsed.isValid())return;
        const qint64 elapsed=previewElapsed.elapsed()/1000;
        QString message;
        if(previewStage=="RENDERED"&&previewImage.isNull()&&elapsed>=5)
            message="Renderer completed, but no preview frame arrived. Check viewer.log and the preview log.";
        else if(previewStage=="RENDERED"){
            message=QString("Rendered %1 in %2 ms. Live preview active.").arg(previewRequestName).arg(previewRendererMs);
            QString displayedDetail=previewDetail;
            displayedDetail.remove(QRegularExpression("\\s*\\(60 fps target\\)"));
            if(animationPreviewActive&&displayedDetail.contains("fps"))message+=" "+displayedDetail;
        }
        else if(previewStage=="ERROR")message=QString("Preview failed for %1 after %2 s: %3. See spiralview-preview.log.")
            .arg(previewRequestName).arg(elapsed).arg(previewDetail);
        else if(previewStage=="EMPTY")message=QString("No visible geometry for %1 after %2 s. See spiralview-preview.log.")
            .arg(previewRequestName).arg(elapsed);
        else {
            const QString stage=previewStage=="CONFIGURED"?"waiting for first rendered frame":
                previewStage=="LOADING"?"resolving model configuration":"waiting for renderer";
            message=QString("Loading %1 — %2 (%3 s elapsed).")
                .arg(previewRequestName,stage).arg(elapsed);
            if(elapsed>=30)message+=" Still waiting; the preview log records the current stage.";
        }
        if(activePreviewState)activePreviewState->setText(message);
        if(progress&&!busy){
            int value=10;
            if(previewStage=="LOADING")value=40;
            else if(previewStage=="CONFIGURED")value=70;
            else if(previewStage=="RENDERED"||previewStage=="ERROR"||previewStage=="EMPTY")value=100;
            const QString kind=animationPreviewActive?"Animation":"Model";
            progress->setRange(0,100);progress->setValue(value);progress->setFormat(previewStage=="RENDERED"?kind+" preview ready — %p%":kind+" preview loading — %p%");
            if(previewStage!=lastPreviewLoggedStage){append("["+kind+" preview] "+message+"\n");lastPreviewLoggedStage=previewStage;}
        }
        if(tabs&&tabs->currentIndex()==(animationPreviewActive?0:1))status->setText(message);
    }
    void pollPreviewStatus() {
        if(previewStatusPath.isEmpty()||previewRequestId==0)return;
        QFile file(previewStatusPath);
        if(file.open(QIODevice::ReadOnly|QIODevice::Text)){
            const QList<QByteArray> lines=file.readAll().split('\n');
            if(lines.size()>=4){
                bool idOk=false,msOk=false;
                const quint64 id=lines[0].trimmed().toULongLong(&idOk);
                const qint64 ms=lines[2].trimmed().toLongLong(&msOk);
                if(idOk&&msOk&&id==previewRequestId){
                    const QString stage=QString::fromUtf8(lines[1].trimmed());
                    const QString detail=QString::fromUtf8(lines[3].trimmed());
                    if(stage!=previewStage||ms!=previewRendererMs||detail!=previewDetail){
                        previewStage=stage;previewRendererMs=ms;
                        previewDetail=detail;
                    }
                }
            }
        }
        pollPreviewFrame();
        updatePreviewFeedback();
        if(previewStage=="ERROR"||previewStage=="EMPTY"){
            if(previewPollTimer)previewPollTimer->stop();
        }
    }
    void previewSource(const QString &source,const QString &clip) {
        const QString runtime=javaExecutable();
        if(source.isEmpty()){status->setText("Select a model in the Models tab first.");return;}
        if(previewProcess){
            if(writePreviewControl(source,clip))status->setText("Loading "+(clip.isEmpty()?QFileInfo(source).fileName():clip)+" in the live preview…");
            else status->setText("Could not update the preview control file.");
            return;
        }
        const QString viewer=backend("spiralview.jar");
        if(!QFileInfo(viewer).isFile()||!QFileInfo(runtime).isFile()){
            status->setText("The packaged SpiralView or a compatible Java runtime is missing.");return;
        }
        if(output->text().trimmed().isEmpty()){
            status->setText("Choose an output folder for the SpiralView startup log.");return;
        }
        const QString code=QDir(game->text()).filePath("code");
        const QStringList jars={"projectx-config.jar","projectx-pcode.jar","lwjgl.jar","lwjgl-opengl.jar","lwjgl-openal.jar",
            "lwjgl-glfw.jar","lwjgl-jawt.jar","lwjgl3-awt.jar","lwjgl-natives-windows.jar","lwjgl-opengl-natives-windows.jar",
            "lwjgl-openal-natives-windows.jar","lwjgl-glfw-natives-windows.jar","commons-beanutils.jar",
            "commons-digester.jar","commons-logging.jar"};
        QStringList classpath{viewer},missing;
        for(const QString &name:jars){const QString path=QDir(code).filePath(name);classpath<<path;if(!QFileInfo(path).isFile())missing<<name;}
        if(!missing.isEmpty()){status->setText("The game installation is missing SpiralView dependencies: "+missing.join(", "));return;}
        QString modelArgument=QDir(game->text()).relativeFilePath(source);
        if(modelArgument.startsWith("../"))modelArgument=source;
        modelArgument=QDir::fromNativeSeparators(modelArgument);
        const QString previewCache=QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        QDir().mkpath(previewCache);
        previewControlPath=QDir(previewCache).filePath("model-preview-"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".txt");
        previewStatusPath=previewControlPath+".status";
        previewFrameBase=previewStatusPath+".frame";
        if(!writePreviewControl(source,clip)){status->setText("Could not create the preview control file.");previewControlPath.clear();previewStatusPath.clear();previewFrameBase.clear();return;}
        QStringList args={"-Xms512m","-Xmx2G","-Xshare:off","-Dcom.threerings.getdown=false","-Dorg.lwjgl.util.NoChecks=true",
            "-Dsun.java2d.d3d=false","-XX:-CreateCoredumpOnCrash","-XX:+SuppressFatalErrorMessage",
            "--add-opens=java.base/java.lang=ALL-UNNAMED","--add-opens=java.base/java.util=ALL-UNNAMED",
            "--enable-native-access=ALL-UNNAMED","-Dappdir="+QDir::fromNativeSeparators(game->text())+"/",
            "-Dresource_dir="+QDir(game->text()).filePath("rsrc"),"-Djava.library.path="+QDir(game->text()).filePath("native"),
            "-classpath",classpath.join(QDir::listSeparator()),"com.torusxo.trs.TrsModelPreview",modelArgument,previewControlPath,previewStatusPath,previewFrameBase};
        QDir().mkpath(output->text());
        const QString previewLog=QDir(output->text()).filePath("spiralview-preview.log");
        auto viewerProcess=new QProcess(this);previewProcess=viewerProcess;previewClosing=false;
        viewerProcess->setWorkingDirectory(game->text());viewerProcess->setProcessChannelMode(QProcess::MergedChannels);
        viewerProcess->setStandardOutputFile(previewLog,QIODevice::Truncate);
        connect(viewerProcess,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[this,viewerProcess,previewLog](int code,QProcess::ExitStatus){
            if(previewProcess==viewerProcess)previewProcess=nullptr;
            clearPreviewWindow();removeFileIfSet(previewControlPath);removeFileIfSet(previewStatusPath);removeFileIfSet(previewFramePath);
            previewControlPath.clear();previewStatusPath.clear();previewFrameBase.clear();previewFramePath.clear();if(previewPollTimer)previewPollTimer->stop();viewerProcess->deleteLater();
            const bool failed=code&&!previewClosing;
            if(activePreviewState)activePreviewState->setText(failed?"Preview renderer exited with an error; check the preview log.":"Preview closed.");
            status->setText(failed?"SpiralView exited with an error. See "+previewLog+" and the game's viewer.log.":"SpiralView preview closed.");
            append(QString("[%1 preview] %2\n").arg(animationPreviewActive?"Animation":"Model",failed?"Renderer exited with an error.":"Preview closed."));
            if(progress&&!busy){progress->setRange(0,1);progress->setValue(failed?0:1);progress->setFormat("%p%");}
            previewClosing=false;
        });
        connect(viewerProcess,&QProcess::errorOccurred,this,[this,viewerProcess,previewLog](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart){if(previewProcess==viewerProcess)previewProcess=nullptr;clearPreviewWindow();removeFileIfSet(previewControlPath);removeFileIfSet(previewStatusPath);removeFileIfSet(previewFramePath);previewControlPath.clear();previewStatusPath.clear();previewFrameBase.clear();previewFramePath.clear();if(previewPollTimer)previewPollTimer->stop();if(activePreviewState)activePreviewState->setText("Could not start preview renderer.");status->setText("Could not start SpiralView. See "+previewLog);viewerProcess->deleteLater();}
        });
        viewerProcess->start(runtime,args);
        status->setText("Starting the background model renderer…");
    }
    void previewModel() {
        if (isLocalAnimation(selection(models))) {
            reportAnimationMessage("Open the exported Blender file to preview local animation.");
            return;
        }
        activePreview=previewPlaceholder;activePreviewState=nullptr;animationPreviewActive=false;
        previewSource(selection(models),{});
    }
    void previewAnimation() {
        if (isLocalAnimation(selection(models))) {
            reportAnimationMessage("Open the exported Blender file to preview local animation.");
            return;
        }
        const QString clip=selection(animations);
        if(clip.isEmpty()){reportAnimationMessage("Choose a clip in Animations.");return;}
        if(selection(models).isEmpty()){reportAnimationMessage("Select a model in the Models tab to preview this animation.");return;}
        activePreview=animationPreview;activePreviewState=nullptr;animationPreviewActive=true;
        previewSource(selection(models),clip);
    }
    static bool isLocalAnimation(const QString &source) {
        static const QStringList formats = {"blend", "fbx", "gltf", "glb"};
        return formats.contains(QFileInfo(source).suffix().toLower());
    }
    QString localBlenderExecutable() const {
        if (!blender->text().isEmpty()) return blenderExecutable();
        const QString installed = QStandardPaths::findExecutable("blender");
        if (!installed.isEmpty()) return installed;
        // Newer .blend formats may require the artist's installed Blender.
        const QString configured = defaults.value("blender").toString();
        if (!configured.isEmpty()) return configured;
#ifdef Q_OS_WIN
        QSettings steam("HKEY_CURRENT_USER\\Software\\Valve\\Steam", QSettings::NativeFormat);
        const QString steamPath = steam.value("SteamPath").toString();
        QFile libraries(QDir(steamPath).filePath("steamapps/libraryfolders.vdf"));
        if (!steamPath.isEmpty() && libraries.open(QIODevice::ReadOnly)) {
            while (!libraries.atEnd()) {
                const auto fields = libraries.readLine().split('"');
                if (fields.size() < 4 || fields[1] != "path") continue;
                const QString folder = QString::fromUtf8(fields[3]).replace("\\\\", "\\");
                const QString path = QDir(folder).filePath("steamapps/common/Blender/blender.exe");
                if (QFileInfo(path).isFile()) return path;
            }
        }
#endif
        return bundledBlender();
    }
    bool hasAnimationCatalog() const {
        return !catalogModel.isEmpty() && catalogModel == selection(models);
    }
    void updateAnimationControls() {
        const bool available = hasAnimationCatalog();
        const QString clip = selection(animations);
        const bool canExport = available && (!mappedAnimations || !legacyClips.isEmpty());
        animationExportButton->setEnabled(!busy && canExport);
        attachModel->setEnabled(!mappedAnimations || canExport);
        fbx->setEnabled(!mappedAnimations || canExport);
        ueNames->setEnabled(!mappedAnimations && !attachModel->isChecked());
        ueCharacter->parentWidget()->setEnabled(!mappedAnimations && !attachModel->isChecked());
        exportSingleAction->setEnabled(canExport && !clip.isEmpty() &&
                                       (!mappedAnimations || legacyClips.contains(clip)));
        animationPlay->setEnabled(available && !clip.isEmpty() && !isLocalAnimation(catalogModel));
    }
    void animationListMessage(const QString &message) {
        catalogModel.clear();
        mappedAnimations = false;
        legacyClips.clear();
        animationExportButton->setToolTip({});
        animations->clear();
        auto row = new QListWidgetItem(message, animations);
        row->setFlags(Qt::NoItemFlags);
        animationFilter->setEnabled(false);
        updateAnimationControls();
    }
    void scanAnimations() {
        if (catalogProcess) {
            auto old = catalogProcess;
            catalogProcess = nullptr;
            old->kill();
            old->deleteLater();
        }
        const QString model = selection(models);
        animationFilter->clear();
        const bool local = isLocalAnimation(model);
        animationModel->setVisible(!model.isEmpty());
        animationModel->setText(model.isEmpty() ? QString() : local ? QFileInfo(model).fileName() : models->currentItem()->text());
        animationModel->setToolTip(QDir::toNativeSeparators(model));
        if (!previewProcess || !animationPreviewActive || previewClosing)
            animationPreview->setText(model.isEmpty() ? "Select a model to see its animations." :
                                      local ? "Open the exported Blender file to preview local clips." :
                                              "Select an animation to preview it.");
        if (model.isEmpty()) {
            animationListMessage("Select a model in the Models tab.");
            return;
        }
        const QString rsrc = QDir(game->text()).filePath("rsrc");
        if (!local && !QDir(rsrc).exists()) {
            animationListMessage("Choose a Spiral Knights installation.");return;
        }
        const QString runtime = local ? localBlenderExecutable() : javaExecutable();
        const QString script = backend(local ? "local_animation.py" : "trs-export.jar");
        if (!QFileInfo(runtime).isFile() || !QFileInfo(script).isFile()) {
            animationListMessage("The animation catalog backend is missing.");return;
        }
        animationListMessage("Reading animations…");
        auto catalog=new QProcess(this);catalogProcess=catalog;
        catalog->setProcessChannelMode(QProcess::MergedChannels);
        catalog->setProgram(runtime);
        if (local)
            catalog->setArguments({"--background", "--factory-startup", "--disable-autoexec", "--python-exit-code", "1",
                                   "--python", script, "--", model, "--catalog"});
        else
            catalog->setArguments({"-Xshare:off","-cp",script+QDir::listSeparator()+QDir(game->text()).filePath("code/*"),"AnimationCatalog",rsrc,model});
        connect(catalog,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[this,catalog,model](int code,QProcess::ExitStatus state){
            const QByteArray output=catalog->readAllStandardOutput();
            if(catalogProcess!=catalog){catalog->deleteLater();return;}
            catalogProcess=nullptr;catalog->deleteLater();
            if (model != selection(models)) return;
            const QByteArray marker="TRS_ANIMATION_CATALOG:";
            const int start=output.lastIndexOf(marker);
            if(code||state!=QProcess::NormalExit||start<0){
                animationListMessage("Could not read animations. See the log.");
                reportAnimationMessage("Could not read animations: "+QString::fromLocal8Bit(output.right(240)).trimmed());return;
            }
            QJsonParseError error;
            const QJsonDocument doc=QJsonDocument::fromJson(output.mid(start+marker.size()).split('\n').first().trimmed(),&error);
            const QJsonValue clips = doc.isArray() ? QJsonValue(doc.array()) : doc.object().value("clips");
            if(error.error!=QJsonParseError::NoError||!clips.isArray()){animationListMessage("Animation catalog returned invalid data.");return;}
            mappedAnimations = doc.object().value("mapped").toBool();
            if (mappedAnimations && QFileInfo(backend("legacy/LegacyAnimation.exe")).isFile()) {
                for (const auto &clip : doc.object().value("fileClips").toArray())
                    legacyClips.insert(clip.toString());
            }
            animations->clear();
            for(const QJsonValue &value:clips.toArray()){
                const QString name=value.toString();
                if (name.isEmpty()) continue;
                auto item=new QListWidgetItem(name,animations);item->setData(Qt::UserRole,name);
                if (mappedAnimations && !legacyClips.contains(name))
                    item->setToolTip("Available in live preview.");
            }
            if (!animations->count()) {
                animationListMessage("No exportable animations for this model.");
                animationPreview->setText("No animation available to preview.");
                return;
            }
            catalogModel = model;
            if (mappedAnimations) {
                animationModel->setText(animationModel->text() +
                    QString("\n%1 mapped clips · %2 available to the legacy exporter")
                        .arg(animations->count()).arg(legacyClips.size()));
                animationExportButton->setToolTip("Uses the original C# exporter for file-based clips.");
            }
            animationFilter->setEnabled(true);
            updateAnimationControls();
            if (!requestedPreviewClip.isEmpty()) {
                const auto matches = animations->findItems(requestedPreviewClip, Qt::MatchExactly);
                requestedPreviewClip.clear();
                if (!matches.isEmpty()) {
                    animations->setCurrentItem(matches.first());
                    previewAnimation();
                }
            }
        });
        connect(catalog,&QProcess::errorOccurred,this,[this,catalog](QProcess::ProcessError e){
            if(e==QProcess::FailedToStart&&catalogProcess==catalog){catalogProcess=nullptr;animationListMessage("Could not start the animation catalog.");reportAnimationMessage(catalog->errorString());catalog->deleteLater();}
        });
        catalog->start();
    }
    QWidget *animationPage() {
        auto page=new QWidget;auto layout=new QVBoxLayout(page);
        layout->setContentsMargins(6,6,6,6);layout->setSpacing(4);
        auto row=new QHBoxLayout;layout->addLayout(row,1);
        auto left=new QVBoxLayout;row->addLayout(left,1);
        animationModel=new QLabel;animationModel->setTextFormat(Qt::PlainText);
        animationModel->setWordWrap(true);animationModel->setMinimumWidth(0);
        animationModel->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        left->addWidget(animationModel);
        animationFilter=new QLineEdit;animationFilter->setPlaceholderText("Filter animations…");left->addWidget(animationFilter);
        animations=new QListWidget;animations->setWordWrap(true);left->addWidget(animations,1);
        auto scan=new QPushButton("Refresh animations");left->addWidget(scan);
        auto right=new QVBoxLayout;row->addLayout(right,2);
        animationPreview=new QLabel("Select a model in Models, then choose and preview an animation.");
        animationPreview->setMinimumHeight(240);animationPreview->setAlignment(Qt::AlignCenter);animationPreview->setWordWrap(true);
        animationPreview->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        animationPreview->setStyleSheet("QLabel{border:1px solid palette(mid);border-radius:4px;background:palette(base);color:palette(text);}");
        right->addWidget(animationPreview,1);
        auto previewControls=new QGridLayout;previewControls->setContentsMargins(0,0,0,0);previewControls->setHorizontalSpacing(6);previewControls->setVerticalSpacing(4);
        animationPlay=new QPushButton("Preview selected animation");previewControls->addWidget(animationPlay,0,0);
        auto close=new QPushButton("Close preview");previewControls->addWidget(close,1,0);
        attachModel=new QCheckBox("Attach selected model in Blender export");previewControls->addWidget(attachModel,0,1);
        fbx=new QCheckBox("Also export FBX clips");previewControls->addWidget(fbx,1,1);
        previewControls->setColumnStretch(0,1);previewControls->setColumnStretch(1,1);right->addLayout(previewControls);
        ueNames=new QCheckBox("Rename source rig to anatomical UE names (without attached model)");right->addWidget(ueNames);
        auto ueForm=new QFormLayout;
        ueCharacter=pathRow(ueForm,"Rigged UE character .blend","ue-character",false);
        ueCharacter->setPlaceholderText("Optional: retarget onto this model's existing 88-bone armature");right->addLayout(ueForm);
        auto ueHint=new QLabel("UE retargeting is separate. Attached-model exports use the selected SK model and its original skeleton.");
        ueHint->setWordWrap(true);right->addWidget(ueHint);
        connect(animationFilter,&QLineEdit::textChanged,this,[this](const QString &s){
            for(int i=0;i<animations->count();i++)animations->item(i)->setHidden(!animations->item(i)->text().contains(s,Qt::CaseInsensitive));
            updateAnimationControls();
        });
        connect(animations,&QListWidget::currentItemChanged,this,[this]{updateAnimationControls();});
        connect(scan,&QPushButton::clicked,this,[this]{scanAnimations();});
        connect(animations,&QListWidget::itemDoubleClicked,this,[this](QListWidgetItem*){previewAnimation();});
        connect(animationPlay,&QPushButton::clicked,this,[this]{previewAnimation();});
        connect(close,&QPushButton::clicked,this,[this]{stopPreview();});
        connect(attachModel,&QCheckBox::toggled,this,[this,ueForm,ueHint](bool checked){
            ueNames->setEnabled(!checked && !mappedAnimations);
            ueCharacter->parentWidget()->setEnabled(!checked && !mappedAnimations);
            ueNames->setVisible(!checked);
            ueForm->setRowVisible(ueCharacter->parentWidget(),!checked);
            ueHint->setVisible(!checked);
            if(checked)ueNames->setChecked(false);
        });
        attachModel->setChecked(true);
        return page;
    }
    void scanModels(const QString &file, QLineEdit *filter) {
        if (modelScan) {
            auto old = modelScan;
            modelScan = nullptr;
            old->kill();
            old->deleteLater();
        }
        const QString root = QDir(game->text()).filePath("rsrc");
        if (game->text().trimmed().isEmpty() || !QDir(root).exists()) {
            status->setText("Choose a Spiral Knights installation first.");
            return;
        }
        auto scan = new QProcess(this);
        modelScan = scan;
        status->setText("Checking model file types…");
        connect(scan,&QProcess::errorOccurred,this,[this,scan](QProcess::ProcessError error){
            if (modelScan == scan && error == QProcess::FailedToStart) {
                modelScan = nullptr;
                status->setText("Could not start model scan. " + scan->errorString());
                scan->deleteLater();
            }
        });
        connect(scan,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,
                [this,scan,root,file,filter](int code,QProcess::ExitStatus state){
            scan->deleteLater();
            if (modelScan != scan) return;
            modelScan = nullptr;
            if (root != QDir(game->text()).filePath("rsrc")) return;
            const QByteArray data = scan->readAllStandardOutput();
            const QByteArray marker = "TRS_MODELS:";
            const int start = data.lastIndexOf(marker);
            const auto doc = QJsonDocument::fromJson(data.mid(start + marker.size()).split('\n').first());
            if (code || state != QProcess::NormalExit || start < 0 || !doc.isArray()) {
                status->setText("Could not read the model list. Check the installation path.");
                append(QString::fromLocal8Bit(scan->readAllStandardError().right(400)));
                return;
            }
            if (!file.isEmpty() && doc.array().isEmpty()) {
                status->setText("That .dat file is not a model. Choose a model configuration.");
                return;
            }
            if (file.isEmpty()) models->clear();
            else filter->clear();
            for (const auto &entry : doc.array()) {
                const QString name = file.isEmpty() ? entry.toString() : QDir(root).relativeFilePath(file);
                auto item = new QListWidgetItem(name, models);
                item->setData(Qt::UserRole, file.isEmpty() ? QDir(root).filePath(name) : file);
                item->setHidden(!name.contains(filter->text(), Qt::CaseInsensitive));
                if (!file.isEmpty()) models->setCurrentItem(item);
            }
            const QString message = file.isEmpty() ? QString("%1 models found.").arg(models->count()) : "Model selected.";
            status->setText(message);
            append("[Models] " + message + "\n");
        });
        scan->start(javaExecutable(), {"-Xshare:off","-cp",backend("trs-export.jar"),"ModelInspect",
                                       file.isEmpty() ? root : file,"--list"});
    }
    QWidget *modelPage() {
        auto page=new QWidget;auto row=new QHBoxLayout(page);
        row->setContentsMargins(6,6,6,6);row->setSpacing(4);
        auto leftLayout=new QVBoxLayout;leftLayout->setContentsMargins(0,0,0,0);leftLayout->setSpacing(4);
        auto filter=new QLineEdit;filter->setPlaceholderText("Filter model paths…");leftLayout->addWidget(filter);
        models=new QListWidget;leftLayout->addWidget(models,1);
        auto scan=new QPushButton("Scan game models");leftLayout->addWidget(scan);
        auto choose=new QPushButton("Choose model…");leftLayout->addWidget(choose);
        modelSummary=new QLabel("Choose a model .dat file. Double-click a model to preview it.");modelSummary->setWordWrap(true);leftLayout->addWidget(modelSummary);
        row->addLayout(leftLayout,1);
        auto details=new QVBoxLayout;details->setContentsMargins(0,0,0,0);details->setSpacing(4);
        previewPollTimer=new QTimer(this);previewPollTimer->setInterval(150);
        connect(previewPollTimer,&QTimer::timeout,this,[this]{pollPreviewStatus();});
        previewHost=new QWidget;previewHost->setMinimumHeight(240);previewHost->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
        auto previewLayout=new QVBoxLayout(previewHost);previewLayout->setContentsMargins(0,0,0,0);
        previewPlaceholder=new QLabel("Select a model and click Preview in SpiralView.\nDouble-click another model to switch the live preview.");
        previewPlaceholder->setAlignment(Qt::AlignCenter);previewPlaceholder->setWordWrap(true);
        previewPlaceholder->setStyleSheet("QLabel{border:1px solid palette(mid);border-radius:4px;background:palette(base);color:palette(text);}");
        previewLayout->addWidget(previewPlaceholder);details->addWidget(previewHost,1);
        auto previewButtons=new QGridLayout;previewButtons->setContentsMargins(0,0,0,0);previewButtons->setHorizontalSpacing(6);previewButtons->setVerticalSpacing(4);
        auto preview=new QPushButton("Preview selected model");previewButtons->addWidget(preview,0,0);
        auto closePreview=new QPushButton("Close preview");previewButtons->addWidget(closePreview,1,0);
        auto blenderPreview=new QPushButton("Export and open static model in Blender");previewButtons->addWidget(blenderPreview,0,1);
        glb=new QCheckBox("Also export a single .glb model");glb->setChecked(true);previewButtons->addWidget(glb,1,1);
        previewButtons->setColumnStretch(0,1);previewButtons->setColumnStretch(1,1);details->addLayout(previewButtons);
        auto modelDetailsToggle=new QToolButton;modelDetailsToggle->setText("Model details");modelDetailsToggle->setCheckable(true);
        modelDetailsToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);modelDetailsToggle->setArrowType(Qt::RightArrow);
        modelDetailsToggle->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);modelDetailsToggle->setMinimumHeight(preview->sizeHint().height());details->addWidget(modelDetailsToggle);
        auto inspectionPanel=new QWidget;auto inspectionLayout=new QVBoxLayout(inspectionPanel);inspectionLayout->setContentsMargins(0,0,0,0);
        auto variantRow=new QFormLayout;modelVariant=new QComboBox;modelVariant->setEnabled(false);variantRow->addRow("Static-set variant",modelVariant);inspectionLayout->addLayout(variantRow);
        modelChoicesBox=new QGroupBox("Choice parameters");modelChoices=new QFormLayout(modelChoicesBox);modelChoicesBox->hide();inspectionLayout->addWidget(modelChoicesBox);
        auto inspectionRow=new QHBoxLayout;
        auto hierarchyColumn=new QVBoxLayout;hierarchyColumn->addWidget(new QLabel("Model hierarchy"));
        modelHierarchy=new QTreeWidget;modelHierarchy->setHeaderLabels({"Part","Kind","Vertices"});modelHierarchy->setMinimumHeight(110);hierarchyColumn->addWidget(modelHierarchy,1);
        auto propertiesColumn=new QVBoxLayout;propertiesColumn->addWidget(new QLabel("Source parameters"));
        modelProperties=new QTreeWidget;modelProperties->setHeaderLabels({"Parameter","Kind","Options"});modelProperties->setMinimumHeight(110);propertiesColumn->addWidget(modelProperties,1);
        inspectionRow->addLayout(hierarchyColumn,1);inspectionRow->addLayout(propertiesColumn,1);inspectionLayout->addLayout(inspectionRow,1);details->addWidget(inspectionPanel);
        const bool modelDetailsExpanded=settings.value("model-details-expanded",false).toBool();
        modelDetailsToggle->setChecked(modelDetailsExpanded);modelDetailsToggle->setArrowType(modelDetailsExpanded?Qt::DownArrow:Qt::RightArrow);inspectionPanel->setVisible(modelDetailsExpanded);
        connect(modelDetailsToggle,&QToolButton::toggled,this,[this,modelDetailsToggle,inspectionPanel](bool expanded){
            modelDetailsToggle->setArrowType(expanded?Qt::DownArrow:Qt::RightArrow);inspectionPanel->setVisible(expanded);settings.setValue("model-details-expanded",expanded);
        });
        row->addLayout(details,2);
        connect(scan,&QPushButton::clicked,this,[this,filter]{scanModels({},filter);});
        connect(filter,&QLineEdit::textChanged,this,[this](const QString &text){
            const QString before = selection(models);
            for(int i=0;i<models->count();i++)models->item(i)->setHidden(!models->item(i)->text().contains(text,Qt::CaseInsensitive));
            if (before != selection(models)) scanAnimations();
        });
        connect(choose,&QPushButton::clicked,this,[this,filter]{
            const QString path=QFileDialog::getOpenFileName(this,"Select model",QDir(game->text()).filePath("rsrc"),"Models (*.dat *.blend *.fbx *.glb *.gltf)");
            if(path.isEmpty())return;
            if (!isLocalAnimation(path)) return scanModels(path, filter);
            if (modelScan) {
                auto old = modelScan;
                modelScan = nullptr;
                old->kill();
                old->deleteLater();
            }
            filter->clear();
            auto item=new QListWidgetItem(QDir(QDir(game->text()).filePath("rsrc")).relativeFilePath(path),models);
            item->setData(Qt::UserRole,path);models->setCurrentItem(item);
        });
        connect(models, &QListWidget::currentItemChanged, this, [this,blenderPreview](QListWidgetItem *item){
            const QString path = item ? item->data(Qt::UserRole).toString() : QString();
            const bool local = isLocalAnimation(path);
            inspectModel(local ? QString() : path);
            if (local) modelSummary->setText("Model export keeps any existing rig and clips. For a single clip, use Animations.");
            blenderPreview->setText(local ? "Export and open model in Blender" : "Export and open static model in Blender");
            static_cast<QPushButton*>(exportButtons[1])->setText(local ? "Export selected model" : "Export static model");
            requestedPreviewClip.clear();
            if (animationPreviewActive && previewProcess) stopPreview();
            if (!batch) scanAnimations();
        });
        connect(models,&QListWidget::itemDoubleClicked,this,[this](QListWidgetItem*){previewModel();});
        connect(preview,&QPushButton::clicked,this,[this]{previewModel();});
        connect(closePreview,&QPushButton::clicked,this,[this]{stopPreview();});
        connect(blenderPreview,&QPushButton::clicked,this,[this]{
            if(selection(models).isEmpty()){status->setText("Choose a model to preview.");return;}
            openModelInBlender=true;start("model",selection(models));
        });
        return page;
    }
protected:
    void resizeEvent(QResizeEvent *event) override {
        QMainWindow::resizeEvent(event);QTimer::singleShot(0,this,[this]{updatePreviewImage();});
    }
    void closeEvent(QCloseEvent *event) override {
        if(busy){status->setText("Cancel the running export before closing.");event->ignore();}
        else {
            if(previewPollTimer)previewPollTimer->stop();
            if(inspectProcess)inspectProcess->kill();
            if(modelScan)modelScan->kill();
            if(catalogProcess)catalogProcess->kill();
            if(previewProcess){auto viewer=previewProcess;viewer->kill();viewer->waitForFinished(1000);}
            clearPreviewWindow();removeFileIfSet(previewControlPath);removeFileIfSet(previewStatusPath);removeFileIfSet(previewFramePath);
            event->accept();
        }
    }
public:
    Studio() {
        QFile paths(QCoreApplication::applicationDirPath()+"/paths.json");
        if(paths.open(QIODevice::ReadOnly))defaults=QJsonDocument::fromJson(paths.readAll()).object();
        loadSceneCatalog();
        setWindowTitle("ThreeRings Studio · " TRS_VERSION " · Preview");resize(1120,820);
        auto scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);setCentralWidget(scroll);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto central=new QWidget;scroll->setWidget(central);auto layout=new QVBoxLayout(central);layout->setContentsMargins(8,6,8,6);layout->setSpacing(4);
        blender=new QLineEdit(this);java=new QLineEdit(this);
        globals=new QLineEdit(backend("scene_global.xml"),this);
        colorNode=new QLineEdit(this);
        blender->hide();java->hide();globals->hide();colorNode->hide();
        const QString bundledNode=backend("Color_Replacement_Node.blend");
        if(QFileInfo(bundledNode).isFile())colorNode->setText(bundledNode);
        auto folderToggle=new QToolButton;folderToggle->setText("Folders");folderToggle->setCheckable(true);
        folderToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);folderToggle->setArrowType(Qt::RightArrow);layout->addWidget(folderToggle);
        auto config=new QWidget;auto form=new QFormLayout(config);form->setContentsMargins(8,2,8,5);form->setVerticalSpacing(3);
        game=pathRow(form,"Spiral Knights installation","game",true);
        output=pathRow(form,"Output folder (reused)","output",true);
        archive=pathRow(form,"Scenes / levels folder","archive",true);
        output->setPlaceholderText("Choose one folder for all named level, skybox and animation exports");
        layout->addWidget(config);
        const bool foldersExpanded=settings.value("folders-expanded",false).toBool();
        folderToggle->setChecked(foldersExpanded);folderToggle->setArrowType(foldersExpanded?Qt::DownArrow:Qt::RightArrow);config->setVisible(foldersExpanded);
        connect(folderToggle,&QToolButton::toggled,this,[this,folderToggle,config](bool expanded){
            folderToggle->setArrowType(expanded?Qt::DownArrow:Qt::RightArrow);config->setVisible(expanded);settings.setValue("folders-expanded",expanded);
        });
        tabs=new QTabWidget;
        tabs->addTab(animationPage(),"Animations");
        tabs->addTab(modelPage(),"Models");
        tabs->addTab(sourcePage("Select a saved SKSA scene. Static geometry, instances and textures are exported; runtime-only effects are listed in the report.",levels,false),"Levels");
        tabs->addTab(sourcePage("Select a skybox wrapper or model. Geometry and parallax metadata are preserved. Camera-follow motion is not baked.",skies,true),"Skyboxes");
        auto recipesPage=new QWidget;auto recipesLayout=new QVBoxLayout(recipesPage);
        auto recipesInfo=new QLabel("Export all recipe definitions and their material, item, level, and property requirements. TRS reads the installed recipe.dat directly and checks every recipe implementation, ingredient, and parameter against the saved XML before resolving derived recipes.");
        recipesInfo->setWordWrap(true);recipesLayout->addWidget(recipesInfo);recipesLayout->addStretch();
        tabs->addTab(recipesPage,"Recipes");
        connect(tabs,&QTabWidget::currentChanged,this,[this]{
            QTimer::singleShot(0,this,[this]{updatePreviewImage();});
        });
        layout->addWidget(tabs,1);
        auto actions=new QHBoxLayout;
        auto exportStack=new QStackedWidget;
        auto animationActionsPage=new QWidget;auto animationActionsRow=new QHBoxLayout(animationActionsPage);animationActionsRow->setContentsMargins(0,0,0,0);
        animationExportButton=new QPushButton("Export animation to Blender");
        animationExportButton->setFixedWidth(188);
        auto animationExportMenu=new QMenu(animationExportButton);
        exportSingleAction=animationExportMenu->addAction("Export single animation");
        auto exportAllAction=animationExportMenu->addAction("Export all animations");
        animationExportButton->setMenu(animationExportMenu);animationActionsRow->addWidget(animationExportButton);animationActionsRow->addStretch();
        exportButtons.append(animationExportButton);exportStack->addWidget(animationActionsPage);
        auto actionPage=[this,exportStack](const QStringList &labels){
            auto page=new QWidget;auto row=new QHBoxLayout(page);row->setContentsMargins(0,0,0,0);
            for(const QString &label:labels){auto button=new QPushButton(label);button->setFixedWidth(188);row->addWidget(button);exportButtons.append(button);}
            row->addStretch();exportStack->addWidget(page);return page;
        };
        actionPage({"Export static model"});
        actionPage({"Export selected level to Blender"});
        actionPage({"Export selected skybox to Blender"});
        actionPage({"Export recipes to JSON"});
        actions->addWidget(exportStack,1);
        cancel=new QPushButton("Cancel");cancel->setEnabled(false);actions->addWidget(cancel);
        openResult=new QPushButton("Open output folder");openResult->setEnabled(false);actions->addWidget(openResult);
        layout->addLayout(actions);
        status=new QLabel("Ready. Configure paths and choose an export.");status->setWordWrap(true);layout->addWidget(status);
        progress=new QProgressBar;progress->setRange(0,1);progress->setValue(0);layout->addWidget(progress);
        log=new QPlainTextEdit;log->setReadOnly(true);log->setMaximumBlockCount(10000);log->setMinimumHeight(82);log->setMaximumHeight(110);layout->addWidget(log);
        connect(game,&QLineEdit::textChanged,this,[this]{
            if (!batch && !isLocalAnimation(selection(models))) scanAnimations();
        });
        scanAnimations();
        connect(exportSingleAction,&QAction::triggered,this,[this]{exportSelectedAnimationRequested=true;start("animation",attachModel->isChecked()?selection(models):QString());});
        connect(exportAllAction,&QAction::triggered,this,[this]{exportSelectedAnimationRequested=false;start("animation",attachModel->isChecked()?selection(models):QString());});
        connect(exportButtons[1],&QAbstractButton::clicked,this,[this]{start("model",selection(models));});
        connect(exportButtons[2],&QAbstractButton::clicked,this,[this]{start("scene",selection(levels));});
        connect(exportButtons[3],&QAbstractButton::clicked,this,[this]{start("skybox",selection(skies));});
        connect(exportButtons[4],&QAbstractButton::clicked,this,[this]{start("recipes",{});});
        connect(tabs,&QTabWidget::currentChanged,exportStack,&QStackedWidget::setCurrentIndex);
        connect(cancel,&QPushButton::clicked,this,[this]{cancelled=true;cancel->setEnabled(false);process.kill();});
        connect(openResult,&QPushButton::clicked,this,[this]{QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(resultPath).absolutePath()));});
        process.setProcessChannelMode(QProcess::MergedChannels);
        connect(&process,&QProcess::readyReadStandardOutput,this,[this]{append(QString::fromLocal8Bit(process.readAllStandardOutput()));});
        connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError e){if(e==QProcess::FailedToStart)finish(false,"Could not start backend: "+process.errorString());});
        connect(&process,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[this](int code,QProcess::ExitStatus state){
            append(QString::fromLocal8Bit(process.readAllStandardOutput()));
            if(cancelled){next();return;}
            if(state!=QProcess::NormalExit||code<0||code>active.maximumExit){finish(false,QString("Failed during %1 (exit %2). See the log and retained partial output.").arg(active.title).arg(code));return;}
            next();
        });
    }
    void startLegacyAnimation(const QString &source) {
        const QString root = QFileInfo(QDir(game->text()).filePath("rsrc")).absoluteFilePath();
        const QString worker = backend("legacy/LegacyAnimation.exe");
        const QString importer = backend("import_legacy_animation.py");
        const QString blenderPath = blenderExecutable();
        if (!QFileInfo(source).isFile() || !QDir(root).exists())
            return finish(false, "Choose a Clyde model in the resource folder.");
        if (!QFileInfo(worker).isFile() || !QFileInfo(importer).isFile() || !QFileInfo(blenderPath).isFile())
            return finish(false, "The legacy exporter or Blender is missing.");
        if (output->text().trimmed().isEmpty())
            return finish(false, "Choose an export folder under Folders.");
        selectedOutput = QFileInfo(output->text().trimmed()).absoluteFilePath();
        if (!QDir().mkpath(selectedOutput))
            return finish(false, "Cannot create the selected export folder.");
        legacyWorkspace = std::make_unique<QTemporaryDir>();
        if (!legacyWorkspace->isValid())
            return finish(false, "Cannot create a working folder for the legacy exporter.");

        previousPrefix.clear();
        currentScene = {};
        exportPrefix = prefixFor("legacy", source, {}, modelExportTitle(source, root));
        if (!selectedAnimationClip.isEmpty()) {
            const QString clip = exportSlug(selectedAnimationClip, 24);
            if (!clip.isEmpty()) exportPrefix += "-" + clip;
            exportPrefix += "-" + QString::fromLatin1(QCryptographicHash::hash(
                selectedAnimationClip.toUtf8(), QCryptographicHash::Sha256).toHex().left(10));
        }
        if (!selectedAnimationAttached) exportPrefix += "-rig";
        logFile.setFileName(QDir(selectedOutput).filePath(exportPrefix + ".export.log"));
        if (!logFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return finish(false, "Cannot write the export log.");
        stagingPath = QDir(selectedOutput).filePath(".trs-stage-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
        if (!QDir().mkpath(stagingPath))
            return finish(false, "Cannot create the export staging folder.");
        resultPath = QDir(stagingPath).filePath("Animation.blend");
        bundlePath = QDir(stagingPath).filePath("scene-report.json");

        const QString glbPath = QDir(legacyWorkspace->path()).filePath("Animation.glb");
        QStringList legacyArgs{root, QFileInfo(source).absoluteFilePath(), glbPath};
        if (!selectedAnimationClip.isEmpty()) legacyArgs << selectedAnimationClip;
        pending.append({"Run original C# animation exporter", worker, legacyArgs});
        QStringList blenderArgs{"--background", "--factory-startup", "--disable-autoexec", "--python-exit-code", "1",
                                "--python", importer, "--", glbPath, resultPath, source};
        QStringList expectedClips = legacyClips.values();
        expectedClips.sort();
        if (!selectedAnimationClip.isEmpty()) expectedClips = {selectedAnimationClip};
        for (const auto &clip : expectedClips) blenderArgs << "--expected" << clip;
        if (fbx->isChecked()) blenderArgs << "--fbx";
        if (glb->isChecked()) blenderArgs << "--glb";
        if (!selectedAnimationAttached) blenderArgs << "--rig-only";
        pending.append({"Import legacy animation in Blender", blenderPath, blenderArgs});
        append("Source: " + source + "\nOutput: " + selectedOutput + "\n");
        setExportButtonsEnabled(false);
        cancel->setEnabled(true);
        openResult->setEnabled(false);
        tabs->setEnabled(false);
        progress->setRange(0,0);
        progress->setFormat("Processing animation");
        next();
    }
    void startLocalAnimation(const QString &source, bool wholeModel = false) {
        const QFileInfo input(source);
        if (!wholeModel && !batch && exportSelectedAnimationRequested && selectedAnimationClip.isEmpty())
            return finish(false, "Select an animation from this model first.");
        const QString target = !wholeModel && (batch || !attachModel->isChecked()) ? ueCharacter->text().trimmed() : QString();
        const QString mapping = wholeModel ? QString() : localBoneMap;
        const QString executable = localBlenderExecutable();
        if (!input.isFile() || !isLocalAnimation(source))
            return finish(false, "Choose an animated .blend, .fbx, .glb or .gltf file.");
        if (!target.isEmpty() && (!QFileInfo(target).isFile() || !target.endsWith(".blend", Qt::CaseInsensitive)))
            return finish(false, "Choose a rigged .blend file as the target.");
        if (!mapping.isEmpty() && (target.isEmpty() || !QFileInfo(mapping).isFile()))
            return finish(false, "A bone map requires a target character and a readable JSON file.");
        if (!QFileInfo(executable).isFile() || !QFileInfo(backend("local_animation.py")).isFile())
            return finish(false, "Check the Blender executable and the local animation backend.");
        if (output->text().trimmed().isEmpty())
            return finish(false, "Choose an export folder under Folders.");
        selectedOutput = QFileInfo(output->text().trimmed()).absoluteFilePath();
        if (!QDir().mkpath(selectedOutput))
            return finish(false, "Cannot create the selected export folder.");
        previousPrefix.clear();
        currentScene = {};
        exportPrefix = prefixFor(wholeModel ? "model" : "local", source, {}, modelExportTitle(source));
        if (!selectedAnimationClip.isEmpty())
            exportPrefix += "-" + QString::fromLatin1(QCryptographicHash::hash(selectedAnimationClip.toUtf8(), QCryptographicHash::Sha256).toHex().left(10));
        if (!target.isEmpty()) {
            QByteArray identity = QFileInfo(target).canonicalFilePath().toUtf8();
            if (!mapping.isEmpty()) identity += "|" + QFileInfo(mapping).canonicalFilePath().toUtf8();
            exportPrefix += "-" + QString::fromLatin1(QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex().left(10));
        }
        for (const auto &path : {source, target}) {
            if (path.isEmpty()) continue;
            for (const auto &suffix : {".blend", ".glb"}) {
                if (QFileInfo(path) == QFileInfo(QDir(selectedOutput).filePath(exportPrefix + suffix)))
                    return finish(false, "Choose a different output folder to preserve the input files.");
            }
        }
        logFile.setFileName(QDir(selectedOutput).filePath(exportPrefix + ".export.log"));
        if (!logFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return finish(false, "Cannot write the export log.");
        stagingPath = QDir(selectedOutput).filePath(".trs-stage-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
        resultPath = QDir(stagingPath).filePath("Animation.blend");
        bundlePath = QDir(stagingPath).filePath("scene-report.json");
        QStringList args = {"--background", "--factory-startup", "--disable-autoexec",
                            "--python-exit-code", "1", "--python", backend("local_animation.py"),
                            "--", input.absoluteFilePath(), resultPath};
        if (!target.isEmpty()) args << "--target" << QFileInfo(target).absoluteFilePath();
        if (!mapping.isEmpty()) args << "--map" << QFileInfo(mapping).absoluteFilePath();
        if (!selectedAnimationClip.isEmpty()) args << "--clip" << selectedAnimationClip;
        if (!wholeModel && fbx->isChecked()) args << "--fbx";
        if (glb->isChecked()) args << "--glb";
        if (wholeModel) args << "--model";
        else if (!batch && !attachModel->isChecked() && target.isEmpty()) args << "--rig-only";
        pending.append({"Process local animations", QFileInfo(executable).absoluteFilePath(), args});
        append("Source: " + input.absoluteFilePath() + "\nOutput: " + selectedOutput + "\n");
        setExportButtonsEnabled(false);
        cancel->setEnabled(true);
        openResult->setEnabled(false);
        tabs->setEnabled(false);
        progress->setRange(0, 0);
        progress->setFormat("Processing animation");
        next();
    }
    void startRecipes() {
        if(busy)return;
        busy=true;cancelled=false;mode="recipes";log->clear();pending.clear();selectedOutput.clear();stagingPath.clear();ueResultPath.clear();
        auto fail=[this](const QString &message){finish(false,message);};
        if(game->text().trimmed().isEmpty()){fail("Choose the Spiral Knights installation folder.");return;}
        if(output->text().trimmed().isEmpty()){fail("Choose an export folder.");return;}
        const QString dat=QDir(game->text()).filePath("rsrc/config/recipe.dat");
        if(!QFileInfo(dat).isFile()){fail("The game recipe.dat file is missing.");return;}
        for(const QString &file:QStringList{"trs-export.jar","recipe-compat.jar","recipe.xml","recipe_property.xml","export_recipes.py"})
            if(!QFileInfo(backend(file)).isFile()){fail("Recipe backend file is missing: "+file);return;}
        const QString python=QDir(QFileInfo(bundledBlender()).absolutePath()).filePath("4.2/python/bin/python.exe");
        if(!QFileInfo(python).isFile()){fail("Packaged Blender Python is missing; restore the complete application folder.");return;}
        const QString javaPath=javaExecutable();
        if(!QFileInfo(javaPath).isFile()){fail("Java executable missing; choose a compatible runtime.");return;}
        selectedOutput=QFileInfo(output->text()).absoluteFilePath();
        if(!QDir().mkpath(selectedOutput)){fail("Cannot create the selected export folder.");return;}
        currentSource=dat;previousPrefix.clear();exportPrefix=prefixFor("recipes",dat,game->text());
        logFile.setFileName(QDir(selectedOutput).filePath(exportPrefix+".export.log"));
        if(!logFile.open(QIODevice::WriteOnly|QIODevice::Truncate)){fail("Cannot replace the recipe export log.");return;}
        append("ThreeRings Studio " TRS_VERSION "\nLog: "+logFile.fileName()+"\nMode: recipes\nSource: "+dat+"\n");
        stagingPath=QDir(selectedOutput).filePath(".trs-stage-"+QUuid::createUuid().toString(QUuid::WithoutBraces));
        const QString binary=QDir(stagingPath).filePath("binary-recipes.json");
        resultPath=QDir(stagingPath).filePath("recipes.json");bundlePath=resultPath;
        pending.append({"Read installed recipe ingredients",javaPath,{"-Xshare:off","--add-opens=java.base/java.lang=ALL-UNNAMED","-cp",backend("recipe-compat.jar")+QDir::listSeparator()+backend("trs-export.jar")+QDir::listSeparator()+QDir(game->text()).filePath("code/*"),"RecipeBinaryExport",dat,binary}});
        pending.append({"Compare and resolve recipe requirements",python,{backend("export_recipes.py"),"--catalog",backend("recipe.xml"),"--properties",backend("recipe_property.xml"),"--binary",binary,"--game-dat",dat,"--output",resultPath}});
        append("Output: "+selectedOutput+"\n");setExportButtonsEnabled(false);cancel->setEnabled(true);openResult->setEnabled(false);tabs->setEnabled(false);progress->setRange(0,0);progress->setFormat("Export in progress");next();
    }
    void start(const QString &kind,const QString &source) {
        if(kind=="recipes"){startRecipes();return;}
        if(busy)return;
        if(kind=="animation" && !batch && (!hasAnimationCatalog() || (mappedAnimations && legacyClips.isEmpty()))) {
            reportAnimationMessage("Choose a model with exportable animations first.");
            return;
        }
        busy=true;cancelled=false;mode=kind;currentSource=source;log->clear();pending.clear();selectedOutput.clear();stagingPath.clear();ueResultPath.clear();
        selectedAnimationClip=kind=="animation"?(batch?batchAnimationClip:(exportSelectedAnimationRequested?selection(animations):QString())):QString();
        selectedAnimationAttached=kind=="animation"?(batch?!batchAnimationModel.isEmpty():attachModel->isChecked()):false;
        const QString model = batch ? batchAnimationModel : selection(models);
        if (kind == "animation" && mappedAnimations && hasAnimationCatalog()) {
            mode = "local";
            if (exportSelectedAnimationRequested && !legacyClips.contains(selectedAnimationClip))
                return finish(false, "Choose a file-based clip to export.");
            selectedAnimationAttached = attachModel->isChecked();
            return startLegacyAnimation(model);
        }
        if (kind == "animation" && isLocalAnimation(model)) {
            mode = "local";
            currentSource = model;
            return startLocalAnimation(model);
        }
        if (kind == "model" && isLocalAnimation(source)) {
            mode = "local";
            return startLocalAnimation(source, true);
        }
        auto fail=[this](const QString &s){finish(false,s);};
        if(game->text().trimmed().isEmpty()){fail("Choose the Spiral Knights installation folder.");return;}
        if(output->text().trimmed().isEmpty()){fail("Choose an export folder.");return;}
        if(kind=="animation"&&exportSelectedAnimationRequested&&!batch&&selectedAnimationClip.isEmpty()){
            fail("Select an animation in the list, or choose Export all animations.");return;
        }
        if(kind=="animation"&&selectedAnimationAttached&&source.isEmpty()){
            fail("Select a model in the Models tab before exporting attached animations.");return;
        }
        if(kind=="animation"&&!selectedAnimationClip.isEmpty()&&selectedAnimationClip.contains("..")){
            fail("Invalid animation name.");return;
        }
        QString destination=QFileInfo(output->text()).absoluteFilePath();
        if(!QDir().mkpath(destination)){fail("Cannot create the selected export folder.");return;}
        selectedOutput=destination;
        currentScene=kind=="scene"?identifyScene(source):SceneIdentity{};
        const QString animationIdentity=kind=="animation"?(selectedAnimationAttached?source:QString())+(selectedAnimationClip.isEmpty()?QString():"|"+selectedAnimationClip):source;
        previousPrefix=prefixFor(kind,animationIdentity,game->text());
        QString displayTitle=currentScene.title;
        if(kind=="model"){
            displayTitle=QFileInfo(source).dir().dirName()+"-"+QFileInfo(source).completeBaseName();
            const QString variant=batchModelVariant.isEmpty()?(modelVariant->currentIndex()>0?modelVariant->currentText():QString()):batchModelVariant;
            if(!variant.isEmpty())displayTitle+="-"+variant;
        }
        if(kind=="animation"&&(!animationIdentity.isEmpty()))
            displayTitle=QString("knight-%1-%2").arg(selectedAnimationAttached?QFileInfo(source).completeBaseName():"animations",selectedAnimationClip.isEmpty()?"all":selectedAnimationClip);
        exportPrefix=prefixFor(kind,animationIdentity,game->text(),displayTitle);
        logFile.setFileName(QDir(destination).filePath(exportPrefix+".export.log"));
        if(!logFile.open(QIODevice::WriteOnly|QIODevice::Truncate)){fail("Cannot replace the export log in the selected folder.");return;}
        append("ThreeRings Studio " TRS_VERSION "\nLog: "+logFile.fileName()+"\nMode: "+kind+"\nSource: "+source+"\n");
        if(!currentScene.title.isEmpty())append("Recognized scene: "+currentScene.title+" ["+currentScene.id+"] via "+currentScene.method+"\n");
        QFile identity(QCoreApplication::applicationDirPath()+"/build-identity.json");
        if(identity.open(QIODevice::ReadOnly))append(QString::fromUtf8(identity.readAll())+"\n");
        QString rsrc=QDir(game->text()).filePath("rsrc");
        if(!QFileInfo::exists(rsrc+"/character/pc/model.dat")){fail("Game resource directory is incomplete.");return;}
        if(!QFileInfo(blenderExecutable()).isFile()){fail("Packaged Blender 4.2 LTS is missing; restore the complete application folder.");return;}
        if((kind!="animation"||selectedAnimationAttached)&&!QFileInfo(source).isFile()){fail("Select a readable source file.");return;}
        if(selectedAnimationAttached){
            const QString resourceRoot=QFileInfo(rsrc).canonicalFilePath();
            const QString modelPath=QFileInfo(source).canonicalFilePath();
            if(!QDir::fromNativeSeparators(modelPath).startsWith(QDir::fromNativeSeparators(resourceRoot)+"/",Qt::CaseInsensitive)){
                fail("The attached model must be inside this game installation's rsrc folder.");return;
            }
        }
        if(!QFileInfo::exists(backend("trs-export.jar"))||!QFileInfo::exists(backend("build_blend.py"))){fail("Backend files missing. Restore the complete application folder.");return;}
        const QString ueModel=kind=="animation"&&!selectedAnimationAttached?ueCharacter->text().trimmed():QString();
        if(!ueModel.isEmpty() && (!QFileInfo(ueModel).isFile() || !ueModel.endsWith(".blend",Qt::CaseInsensitive))){
            fail("Choose a readable rigged UE character .blend file.");return;
        }
        stagingPath=QDir(destination).filePath(".trs-stage-"+QUuid::createUuid().toString(QUuid::WithoutBraces));
        const QString javaPath=javaExecutable();
        if(!QFileInfo(javaPath).isFile()){fail("Java executable missing. Use the complete release or specify a compatible runtime with --java.");return;}
        const QStringList javaArgs={"-Xmx4g","-Xshare:off","-Dtrs.legacyPlaceables="+backend("placeable.xml"),"-cp",
            backend("trs-export.jar")+QDir::listSeparator()+QDir(game->text()).filePath("code/*")};
        QStringList args=javaArgs+QStringList{kind=="animation"?"KnightAnimationExport":"SceneExport",rsrc};
        if(kind!="animation")args<<source;
        args<<stagingPath;
        if(kind=="animation"&&!selectedAnimationClip.isEmpty())args<<selectedAnimationClip;
        if(kind!="animation"&&!globals->text().isEmpty()){
            if(!QFileInfo(globals->text()).isFile()){fail("Legacy globals XML path does not exist. Select it or clear the field.");return;}
            args<<globals->text();
        }
        if(kind=="scene"){
            if(globals->text().isEmpty())args<<"";
            args<<currentScene.title<<currentScene.id<<currentScene.method;
        }else if(kind=="model"){
            if(globals->text().isEmpty())args<<"";
            const QString variant=batchModelVariant.isEmpty()?(modelVariant->currentIndex()>0?modelVariant->currentData().toString():QString()):batchModelVariant;
            if(!variant.isEmpty())args<<"Model="+variant;
            for(auto it=modelChoiceEditors.cbegin();it!=modelChoiceEditors.cend();++it)
                if(it.value()->currentIndex()>0)args<<it.key()+"="+it.value()->currentData().toString();
        }
        pending.append({"Extract game data",javaPath,args});
        if(selectedAnimationAttached){
            QStringList modelArgs=javaArgs+QStringList{
                "SceneExport",rsrc,source,stagingPath+"/model",globals->text().isEmpty()?QString():globals->text()};
            const QString variant=batchModelVariant.isEmpty()?(modelVariant->currentIndex()>0?modelVariant->currentData().toString():QString()):batchModelVariant;
            if(!variant.isEmpty())modelArgs<<"Model="+variant;
            for(auto it=modelChoiceEditors.cbegin();it!=modelChoiceEditors.cend();++it)
                if(it.value()->currentIndex()>0)modelArgs<<it.key()+"="+it.value()->currentData().toString();
            pending.append({"Extract selected model and skin weights",javaPath,modelArgs});
        }
        bundlePath=stagingPath+(kind=="animation"?"/knight-animations.json":"/scene.json");resultPath=stagingPath+"/"+(kind=="animation"?"Knight-Animations.blend":kind=="scene"?"Level.blend":kind=="model"?"Model.blend":"Skybox.blend");
        QString logicalBundle=QDir(destination).filePath(exportPrefix+"."+(kind=="animation"?"knight-animations.json":"scene.json"));
        QStringList blendArgs={"--background","--factory-startup","--python-exit-code","1","--python",backend("build_blend.py"),"--",kind,bundlePath,resultPath,"--logical-bundle",logicalBundle};
        if(kind=="animation"&&ueNames->isChecked()&&!selectedAnimationAttached)blendArgs<<"--ue-names";
        if(kind=="animation"&&!selectedAnimationClip.isEmpty())blendArgs<<"--clip"<<selectedAnimationClip;
        if(selectedAnimationAttached)blendArgs<<"--model-bundle"<<stagingPath+"/model/scene.json"<<"--logical-model-bundle"<<QDir(destination).filePath(exportPrefix+".scene.json");
        if(kind=="animation"&&fbx->isChecked()&&ueModel.isEmpty())blendArgs<<"--fbx";
        if(kind=="model"&&glb->isChecked())blendArgs<<"--glb";
        if(!colorNode->text().isEmpty()){
            if(!QFileInfo(colorNode->text()).isFile()){fail("Color node library does not exist.");return;}
            blendArgs<<"--color-node"<<colorNode->text();
        }
        pending.append({"Build Blender file",blenderExecutable(),blendArgs});
        if(!ueModel.isEmpty()){
            if(!QFileInfo(backend("retarget_ue.py")).isFile()){
                fail("UE retarget script is missing from the package.");return;
            }
            ueResultPath=stagingPath+"/UE-Retargeted.blend";
            QStringList retargetArgs={"--background",ueModel,"--python-exit-code","1","--python",backend("retarget_ue.py"),"--",
                                      resultPath,ueResultPath,stagingPath+"/ue-retarget-report.json"};
            if(fbx->isChecked()){
                retargetArgs<<"--fbx-directory"<<stagingPath+"/ue-fbx";
                if(!batchUeFbxClips.isEmpty())retargetArgs<<"--fbx-clips"<<batchUeFbxClips;
            }
            pending.append({"Retarget onto UE character",blenderExecutable(),retargetArgs});
        }
        append("Output: "+destination+"\nJava: "+javaPath+"\n");setExportButtonsEnabled(false);cancel->setEnabled(true);openResult->setEnabled(false);tabs->setEnabled(false);progress->setRange(0,0);progress->setFormat("Export in progress");next();
    }
    void commandLine(const QCommandLineParser &parser) {
        for(auto pair:QList<QPair<QString,QLineEdit*>>{{"game",game},{"blender",blender},{"java",java},{"output",output},{"globals",globals},{"archive",archive},{"color-node",colorNode},{"ue-character",ueCharacter}})
            if(parser.isSet(pair.first))pair.second->setText(parser.value(pair.first));
        ueNames->setChecked(parser.isSet("ue-names")&&!parser.isSet("source-names"));fbx->setChecked(parser.isSet("fbx"));
        localBoneMap = parser.value("bone-map");
        if (parser.isSet("batch") && (isLocalAnimation(parser.value("animation-model")) ||
            (parser.value("batch") == "model" && isLocalAnimation(parser.value("source")))))
            glb->setChecked(parser.isSet("glb"));
        batchModelVariant=parser.value("model-variant");
        batchUeFbxClips=parser.value("ue-fbx-clips");
        batchAnimationClip=parser.value("animation-clip");
        batchAnimationModel=parser.value("animation-model");
        if(parser.isSet("window-size")){
            const QStringList size=parser.value("window-size").split('x');
            if(size.size()==2)resize(qMax(640,size[0].toInt()),qMax(480,size[1].toInt()));
        }
        if(parser.isSet("tab")){
            const QString tab=parser.value("tab");
            tabs->setCurrentIndex(tab=="models"?1:tab=="levels"?2:tab=="skyboxes"?3:tab=="recipes"?4:0);
        }
        if(parser.isSet("preview-source")){
            const QString source=QFileInfo(parser.value("preview-source")).absoluteFilePath();
            auto item=new QListWidgetItem(QDir(QDir(game->text()).filePath("rsrc")).relativeFilePath(source),models);
            item->setData(Qt::UserRole,source);models->setCurrentItem(item);
            if(parser.isSet("preview-animation")){
                requestedPreviewClip=parser.value("preview-animation");
                tabs->setCurrentIndex(0);
            }else{
                tabs->setCurrentIndex(1);
                QTimer::singleShot(500,this,[this]{previewModel();});
            }
        }
        if(parser.isSet("batch")){
            batch=true;QString kind=parser.value("batch");
            if(kind=="animation"&&!parser.isSet("ue-character"))ueCharacter->clear();
            tabs->setCurrentIndex(kind=="model"?1:kind=="scene"?2:kind=="skybox"?3:kind=="recipes"?4:0);
            QTimer::singleShot(0,this,[this,kind,&parser]{
                if(kind!="animation"&&kind!="scene"&&kind!="skybox"&&kind!="model"&&kind!="recipes"){QCoreApplication::exit(2);return;}
                start(kind,kind=="animation"?batchAnimationModel:parser.value("source"));
            });
            if(parser.isSet("cancel-after-ms"))QTimer::singleShot(qMax(1,parser.value("cancel-after-ms").toInt()),this,[this]{cancel->click();});
        }
        if(parser.isSet("screenshot"))QTimer::singleShot(parser.isSet("preview-source")?7000:2500,this,[this,&parser]{
            const QPixmap image=grab();
            image.save(parser.value("screenshot"));if(!batch)qApp->quit();
        });
        if(parser.isSet("close-after-ms"))QTimer::singleShot(qMax(1,parser.value("close-after-ms").toInt()),this,[this]{close();});
    }
};

int main(int argc,char **argv) {
    QApplication app(argc,argv);app.setApplicationName("ThreeRingsStudio");app.setOrganizationName("ThreeRingsSharp");app.setApplicationVersion(TRS_VERSION);
    QCommandLineParser parser;parser.setApplicationDescription("ThreeRings Studio export frontend");parser.addHelpOption();parser.addVersionOption();
    for(const auto &name:{"batch","source","game","blender","java","output","globals","archive","screenshot","color-node","cancel-after-ms","close-after-ms","model-variant","tab","ue-character","ue-fbx-clips","preview-source","preview-animation","animation-clip","animation-model","window-size"})parser.addOption({name,QString("Set %1").arg(name),"value"});
    parser.addOption({"bone-map", "Source to target bone names for local animation retargeting", "file"});
    parser.addOption({"ue-names","Rename the exported source rig to anatomical UE bone names"});
    parser.addOption({"source-names","Keep original SK bone names (legacy override)"});parser.addOption({"fbx","Also export animation FBX files"});
    parser.addOption({"glb","Also export a single GLB for a selected model (enabled by default)"});parser.process(app);
    Studio window;if(!parser.isSet("batch")||parser.isSet("screenshot"))window.show();window.commandLine(parser);return app.exec();
}

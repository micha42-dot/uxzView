#include <QSettings>
#include "core/image_storage.h"
#include "core/image_document.h"
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/file_operations.h"
#include "core/file_revision.h"
#include "core/codec_registry.h"
#include "core/batch_processor.h"
#include "core/image_catalog.h"
#include <QScopeGuard>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStorageInfo>
#include <QtTest>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
namespace {
bool put(const QString &path, const QByteArray &bytes) {
    QFile file(path); return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
QByteArray get(const QString &path) { QFile file(path); return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray(); }
}
class FileOperationTests : public QObject {
    Q_OBJECT
    QTemporaryDir temporary_;
  private slots:
    void init() {
        ix::configureImageStorage({false});
        QSettings().setValue(QStringLiteral("performance/swapEnabled"), false);
    }
    void initTestCase() {
        ix::initializeImageMemoryLimit(512);
        ix::configureImageStorage({false});
        QVERIFY(temporary_.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("IxViewFileOperationTests"));
        QCoreApplication::setApplicationName(QStringLiteral("Isolated"));
        // Keep the suite off the real user profile: without an explicit path
        // QSettings writes to HKCU on Windows and leaves test keys behind.
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary_.path());
        qApp->setProperty("ixStorageData", temporary_.filePath(QStringLiteral("data")));
    }
    void operationsDoNotCreateHistory_data() {
        QTest::addColumn<QString>("kind");
        for (const auto *kind : {"copy", "move", "delete"}) QTest::newRow(kind) << QString::fromLatin1(kind);
    }
    void operationsDoNotCreateHistory() {
        QFETCH(QString, kind); QTemporaryDir folder; QVERIFY(folder.isValid());
        const auto source = folder.filePath(QStringLiteral("source.bin"));
        const auto target = folder.filePath(QStringLiteral("target.bin"));
        QVERIFY(put(source, "original pixels"));
        const auto before = ix::imageFileKey(source);
        ix::FileOperations operations([&](const QString &path, QString *trash) {
            *trash = target; return QFile::rename(path, target) ? QString() : QStringLiteral("failure");
        });
        const auto result = operations.perform(kind, source, target);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error)); QVERIFY(result.applied);
        QCOMPARE(get(target), QByteArray("original pixels"));
        QCOMPARE(QFileInfo::exists(source), kind == QStringLiteral("copy"));
        if (kind != QStringLiteral("delete")) {
            QCOMPARE(result.sourceRevision, before); QCOMPARE(result.targetRevision, ix::imageFileKey(target));
        }
        QVERIFY(!QFileInfo::exists(temporary_.filePath(QStringLiteral("data/file-journal"))));
    }
    void rejectsExistingTargetsAndChangedSources_data() {
        QTest::addColumn<QString>("kind");QTest::addColumn<bool>("peerWrite");
        for (const auto *kind : {"copy", "move"}) for (bool peer : {false,true})
            QTest::newRow((QByteArray(kind)+(peer?"-changed":"-exists")).constData()) << QString::fromLatin1(kind) << peer;
    }
    void rejectsExistingTargetsAndChangedSources() {
        QFETCH(QString, kind); QFETCH(bool, peerWrite); QTemporaryDir folder;
        const auto source=folder.filePath(QStringLiteral("source")), target=folder.filePath(QStringLiteral("target"));
        QVERIFY(put(source,"original")); if (!peerWrite) QVERIFY(put(target,"keep"));
        ix::FileOperations operations({}, [&] {
            return !peerWrite || put(source,"changed by peer") ? QString() : QStringLiteral("fixture failure");
        });
        const auto result=operations.perform(kind,source,target); QVERIFY(!result.applied && !result.error.isEmpty());
        QCOMPARE(get(source),peerWrite?QByteArray("changed by peer"):QByteArray("original"));
        QCOMPARE(QFileInfo::exists(target),!peerWrite); if(!peerWrite) QCOMPARE(get(target),QByteArray("keep"));
    }
    void trashRejectsSourceChangedDuringPreparation() {
        QTemporaryDir folder;
        const auto source = folder.filePath(QStringLiteral("changed.bin"));
        QVERIFY(put(source, "original"));
        bool trashed = false;
        ix::FileOperations operations([&](const QString &, QString *) {
            trashed = true; return QString();
        }, [&] { return put(source, "new external pixels") ? QString() : QStringLiteral("fixture failure"); });
        const auto result = operations.perform(QStringLiteral("delete"), source);
        QVERIFY(!result.applied && !result.error.isEmpty());
        QVERIFY(!trashed);
        QCOMPARE(get(source), QByteArray("new external pixels"));
    }
    void unindexedRenameDoesNotRewriteCatalog() {
        QTemporaryDir folder;
        const auto prior = qApp->property("ixStorageData");
        const auto restore = qScopeGuard([&] { qApp->setProperty("ixStorageData", prior); });
        qApp->setProperty("ixStorageData", folder.path());
        const auto source = folder.filePath(QStringLiteral("source.bin"));
        const auto target = folder.filePath(QStringLiteral("target.bin"));
        const auto catalog = folder.filePath(QStringLiteral("catalog.json"));
        QVERIFY(put(source, "pixels"));
        const QByteArray original = "{\n  \"another-image.png\": {\"rating\": 4}\n}\n";
        QVERIFY(put(catalog, original));
        const auto revision = ix::imageFileKey(catalog);
        const auto result = ix::FileOperations().perform(QStringLiteral("move"), source, target);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.applied);
        QCOMPARE(get(catalog), original);
        QCOMPARE(ix::imageFileKey(catalog), revision);
    }
    void unindexedMovesClearOldTargetAnnotations() {
        QTemporaryDir folder;
        const auto prior = qApp->property("ixStorageData");
        const auto restore = qScopeGuard([&] { qApp->setProperty("ixStorageData", prior); });
        qApp->setProperty("ixStorageData", folder.filePath(QStringLiteral("data")));
        ix::ImageCatalog catalog;
        const auto source = folder.filePath(QStringLiteral("first"));
        const auto target = folder.filePath(QStringLiteral("reused"));
        const auto second = folder.filePath(QStringLiteral("second"));
        const auto third = folder.filePath(QStringLiteral("third"));
        const auto next = folder.filePath(QStringLiteral("next"));
        const auto final = folder.filePath(QStringLiteral("final"));
        for (const auto &path : {source, second, third}) QVERIFY(put(path, "new pixels"));
        QVERIFY(catalog.setAnnotations({target, next, final}, 5, QStringLiteral("red")).isEmpty());
        const auto single = ix::FileOperations().perform(QStringLiteral("move"), source, target);
        QVERIFY(single.applied);
        QVERIFY(single.warning.isEmpty());
        QVERIFY(catalog.record(target).isEmpty());

        ix::FileOperations::CatalogBatch batch;
        ix::FileOperations operations({}, {}, &batch);
        QVERIFY(operations.perform(QStringLiteral("move"), second, next).applied);
        QVERIFY(operations.perform(QStringLiteral("move"), third, final).applied);
        QVERIFY(batch.commit().isEmpty());
        QVERIFY(catalog.record(next).isEmpty());
        QVERIFY(catalog.record(final).isEmpty());
    }
    void rejectsStaleSourceAuthorization_data() {
        QTest::addColumn<QString>("kind");
        for (const auto *kind : {"copy", "move", "delete"}) QTest::newRow(kind) << QString::fromLatin1(kind);
    }
    void rejectsStaleSourceAuthorization() {
        QFETCH(QString, kind);
        QTemporaryDir folder;
        const auto source = folder.filePath(QStringLiteral("source"));
        const auto target = folder.filePath(QStringLiteral("target"));
        QVERIFY(put(source, "original"));
        const auto expected = ix::imageFileKey(source);
        QVERIFY(put(source, "replaced during confirmation"));
        bool trashed = false;
        ix::FileOperations operations([&](const QString &, QString *) { trashed = true; return QString(); });
        const auto result = operations.perform(kind, source, target, expected);
        QVERIFY(!result.applied && !result.error.isEmpty()); QVERIFY(!trashed);
        QCOMPARE(get(source), QByteArray("replaced during confirmation"));
        QVERIFY(!QFileInfo::exists(target));
    }
    void lateDestinationsAreNeverOverwritten_data() {
        QTest::addColumn<QString>("kind"); QTest::addColumn<bool>("directory");
        for (const auto &kind : {QStringLiteral("copy"),QStringLiteral("move")}) {
            QTest::newRow((kind+QStringLiteral("-file")).toLatin1().constData()) << kind << false;
            QTest::newRow((kind+QStringLiteral("-directory")).toLatin1().constData()) << kind << true;
        }
    }
    void lateDestinationsAreNeverOverwritten() {
        QFETCH(QString,kind); QFETCH(bool,directory);
        QTemporaryDir folder;
        const auto source=folder.filePath(QStringLiteral("source")), target=folder.filePath(QStringLiteral("target"));
        QVERIFY(put(source,"original source")); bool prepared=false;
        ix::FileOperations operations({}, [&] {
            prepared = directory ? QDir().mkpath(target) : put(target,"other writer");
            if (directory) prepared = prepared && put(target+QStringLiteral("/keep"),"keep");
            return QString();
        });
        const auto result=operations.perform(kind,source,target);
        QVERIFY(prepared); QVERIFY(!result.applied); QVERIFY(!result.error.isEmpty());
        QCOMPARE(get(source),QByteArray("original source"));
        QCOMPARE(get(directory ? target+QStringLiteral("/keep") : target),
                 directory ? QByteArray("keep") : QByteArray("other writer"));
    }
    void atomicPublicationRefusesAnAlreadyClaimedName() {
        QTemporaryDir folder;
        const auto target = folder.filePath(QStringLiteral("output.png"));
        bool peerPublished = false;
        const auto error = ix::writeAtomically(target, false, [](QIODevice &file) {
            return file.write("new export") == 10 ? QString() : file.errorString();
        }, [&] {
            peerPublished = put(target, "other writer");
            return QString();
        });
        QVERIFY(peerPublished);
        QVERIFY(!error.isEmpty());
        QCOMPARE(get(target), QByteArray("other writer"));
        QCOMPARE(QDir(folder.path()).entryList(QDir::Files | QDir::Hidden), QStringList{QStringLiteral("output.png")});
    }
#ifdef Q_OS_WIN
    void newExportRetriesSharingViolation_data() {
        QTest::addColumn<bool>("cancel");
        QTest::newRow("released") << false;
        QTest::newRow("cancel-during-retry") << true;
    }
    void newExportRetriesSharingViolation() {
        QFETCH(bool, cancel);
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto target = folder.filePath(QStringLiteral("output.jpg"));
        HANDLE reader = INVALID_HANDLE_VALUE;
        const auto cleanup = qScopeGuard([&] {
            if (reader != INVALID_HANDLE_VALUE) CloseHandle(reader);
        });
        int writes = 0, checks = 0;
        const auto result = ix::writeAtomically(target, false, [&](QIODevice &file) {
            ++writes;
            return file.write("export") == 6 ? QString() : file.errorString();
        }, [&] {
            ++checks;
            if (checks == 1) {
                const auto files = QDir(folder.path()).entryList(QDir::Files | QDir::Hidden);
                if (files.size() != 1) return QStringLiteral("missing staged file");
                const auto path = QDir::toNativeSeparators(folder.filePath(files.front()));
                reader = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (reader == INVALID_HANDLE_VALUE) return QStringLiteral("cannot lock staged file");
            } else if (reader != INVALID_HANDLE_VALUE) {
                CloseHandle(reader);
                reader = INVALID_HANDLE_VALUE;
                if (cancel) return QStringLiteral("cancelled");
            }
            return QString();
        });
        QCOMPARE(writes, 1);
        QVERIFY(checks >= 2);
        QCOMPARE(result, cancel ? QStringLiteral("cancelled") : QString());
        QCOMPARE(QFileInfo::exists(target), !cancel);
        if (!cancel) QCOMPARE(get(target), QByteArray("export"));
        QCOMPARE(QDir(folder.path()).entryList(QDir::Files | QDir::Hidden).size(), cancel ? 0 : 1);
    }
#endif
#ifdef Q_OS_LINUX
    void crossVolumeMovePublishesCompleteFile() {
        QTemporaryDir sourceFolder, targetFolder(QStringLiteral("/dev/shm/uxzview-move-XXXXXX"));
        if (!sourceFolder.isValid() || !targetFolder.isValid() ||
            QStorageInfo(sourceFolder.path()).device() == QStorageInfo(targetFolder.path()).device())
            QSKIP("Two writable local filesystems are required for this native Linux check.");
        const auto source=sourceFolder.filePath(QStringLiteral("source")), target=targetFolder.filePath(QStringLiteral("target"));
        const QByteArray bytes(3*1024*1024,'x'); QVERIFY(put(source,bytes));
        const auto result=ix::FileOperations().perform(QStringLiteral("move"),source,target);
        QVERIFY2(result.applied,qPrintable(result.error));
        QVERIFY(!QFileInfo::exists(source)); QCOMPARE(get(target),bytes);
        QCOMPARE(QDir(targetFolder.path()).entryList(QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot).size(),0);
    }
#endif
    void classicBatchRelocatesCatalogOnce() {
        QTemporaryDir folder;
        const auto prior = qApp->property("ixStorageData");
        const auto restore = qScopeGuard([&] { qApp->setProperty("ixStorageData", prior); });
        qApp->setProperty("ixStorageData", folder.filePath(QStringLiteral("data")));
        ix::BatchOptions options; options.renameOnly = true;
        options.outputDirectory = folder.path(); options.namePattern = QStringLiteral("renamed-##");
        for (int i=0;i<4;++i) {
            const auto path=folder.filePath(QStringLiteral("source%1.bin").arg(i));
            QVERIFY(put(path,QByteArray::number(i))); options.inputs.append(path);
        }
        ix::ImageCatalog catalog;
        QVERIFY(catalog.setAnnotations(options.inputs,3,QStringLiteral("green")).isEmpty());
        const auto catalogPath=folder.filePath(QStringLiteral("data/catalog.json"));
        const auto original=get(catalogPath);
        std::atomic_bool cancel=false; int reports=0;
        const auto results=ix::BatchProcessor::run(options,cancel,[&](int,int) {
            ++reports; QCOMPARE(get(catalogPath),original);
        });
        QCOMPARE(reports,4); QCOMPARE(results.size(),4);
        for (const auto &result:results) {
            QVERIFY(result.moved); QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QVERIFY(catalog.record(result.input).isEmpty());
            QCOMPARE(catalog.record(result.output).value(QStringLiteral("rating")).toInt(),3);
        }
    }
    void catalogBatchPreservesReusedNamesAndConcurrentAnnotations() {
        QTemporaryDir folder;
        const auto prior = qApp->property("ixStorageData");
        const auto restore = qScopeGuard([&] { qApp->setProperty("ixStorageData", prior); });
        qApp->setProperty("ixStorageData", folder.filePath(QStringLiteral("data")));
        const auto a=folder.filePath(QStringLiteral("a")), b=folder.filePath(QStringLiteral("b"));
        const auto c=folder.filePath(QStringLiteral("c")), d=folder.filePath(QStringLiteral("d"));
        const auto unrelated=folder.filePath(QStringLiteral("unrelated"));
        QVERIFY(put(a,"first")); QVERIFY(put(c,"second"));
        ix::ImageCatalog catalog;
        QVERIFY(catalog.setAnnotation(a,3,QStringLiteral("green")).isEmpty());
        QVERIFY(catalog.setAnnotation(c,5,QStringLiteral("red")).isEmpty());
        ix::FileOperations::CatalogBatch batch;
        ix::FileOperations operations({}, {}, &batch);
        for (const auto &move : QList<QPair<QString,QString>>{{a,b},{c,a},{a,d},{b,a}})
            QVERIFY(operations.perform(QStringLiteral("move"),move.first,move.second).applied);
        const auto annotationError = catalog.setAnnotation(unrelated,4,QStringLiteral("blue"));
        QVERIFY2(annotationError.isEmpty(),qPrintable(annotationError));
        QVERIFY(batch.commit().isEmpty());
        QCOMPARE(catalog.record(a).value(QStringLiteral("rating")).toInt(),3);
        QCOMPARE(catalog.record(d).value(QStringLiteral("rating")).toInt(),5);
        QCOMPARE(catalog.record(unrelated).value(QStringLiteral("rating")).toInt(),4);
        QVERIFY(catalog.record(b).isEmpty()); QVERIFY(catalog.record(c).isEmpty());
    }
    void cancelledClassicBatchFlushesAppliedRelocations() {
        QTemporaryDir folder;
        const auto prior=qApp->property("ixStorageData");
        const auto restore=qScopeGuard([&] { qApp->setProperty("ixStorageData",prior); });
        qApp->setProperty("ixStorageData",folder.filePath(QStringLiteral("data")));
        ix::BatchOptions options; options.renameOnly=true;
        options.outputDirectory=folder.path(); options.namePattern=QStringLiteral("renamed-##");
        for (int i=0;i<4;++i) {
            const auto path=folder.filePath(QStringLiteral("source%1.bin").arg(i));
            QVERIFY(put(path,"data")); options.inputs.append(path);
        }
        ix::ImageCatalog catalog;
        QVERIFY(catalog.setAnnotations(options.inputs,2,QString()).isEmpty());
        std::atomic_bool cancel=false;
        const auto results=ix::BatchProcessor::run(options,cancel,[&](int done,int) { if (done==2) cancel=true; });
        QCOMPARE(results.size(),2);
        for (const auto &entry:results) {
            QVERIFY(entry.moved); QVERIFY(catalog.record(entry.input).isEmpty());
            QCOMPARE(catalog.record(entry.output).value(QStringLiteral("rating")).toInt(),2);
        }
        QCOMPARE(catalog.record(options.inputs[2]).value(QStringLiteral("rating")).toInt(),2);
    }
    void batchResultsKeepIdentityAcrossRunsAndReusedNames() {
        QTemporaryDir folder;
        const auto prior = qApp->property("ixStorageData");
        const auto restore = qScopeGuard([&] { qApp->setProperty("ixStorageData", prior); });
        qApp->setProperty("ixStorageData", folder.filePath(QStringLiteral("data")));
        const auto a = folder.filePath(QStringLiteral("a")), b = folder.filePath(QStringLiteral("b"));
        const auto c = folder.filePath(QStringLiteral("c")), d = folder.filePath(QStringLiteral("d"));
        QVERIFY(put(a, "first")); QVERIFY(put(c, "second"));
        ix::BatchFileChanges changes;
        ix::FileOperations operations;
        for (const auto &move : QList<QPair<QString, QString>>{{a,b}, {c,a}, {a,d}, {b,a}}) {
            const auto outcome = operations.perform(QStringLiteral("move"), move.first, move.second);
            QVERIFY2(outcome.error.isEmpty(), qPrintable(outcome.error)); QVERIFY(outcome.applied);
            changes.add({move.first, move.second, outcome.error, outcome.applied,
                         outcome.sourceRevision, outcome.targetRevision});
        }
        QCOMPARE(changes.resolve(a), a); QCOMPARE(changes.resolve(c), d);
        QCOMPARE(get(changes.resolve(a)), QByteArray("first"));
        QCOMPARE(get(changes.resolve(c)), QByteArray("second"));
        QVERIFY(changes.relocation(a).has_value());
        QCOMPARE(changes.relocation(a)->targetRevision, ix::imageFileKey(a));
        const QSet<QString> affected{a,b,c,d};
        const auto paths = changes.affectedPaths();
        QCOMPARE(QSet<QString>(paths.begin(), paths.end()), affected);
        changes.add({QStringLiteral("untouched"), QStringLiteral("failed"), QStringLiteral("rejected"), false});
        QCOMPARE(changes.resolve(QStringLiteral("untouched")), QStringLiteral("untouched"));
        QVERIFY(!changes.affectedPaths().contains(QStringLiteral("failed")));
    }
    void batchRelocationRejectsPixelReuseAfterExternalRewrite() {
        QTemporaryDir folder;
        const auto prior = qApp->property("ixStorageData");
        const auto restore = qScopeGuard([&] { qApp->setProperty("ixStorageData", prior); });
        qApp->setProperty("ixStorageData", folder.filePath(QStringLiteral("data")));
        const auto a=folder.filePath(QStringLiteral("a")), b=folder.filePath(QStringLiteral("b"));
        const auto c=folder.filePath(QStringLiteral("c"));
        QVERIFY(put(a, "original"));
        ix::FileOperations operations; ix::BatchFileChanges changes;
        auto first=operations.perform(QStringLiteral("move"),a,b); QVERIFY(first.applied);
        changes.add({a,b,first.error,true,first.sourceRevision,first.targetRevision});
        QVERIFY(put(b, "external replacement"));
        auto second=operations.perform(QStringLiteral("move"),b,c); QVERIFY(second.applied);
        changes.add({b,c,second.error,true,second.sourceRevision,second.targetRevision});
        QCOMPARE(changes.resolve(a),c);
        QVERIFY(changes.relocation(a)->sourceRevision.isEmpty());
        QCOMPARE(get(c),QByteArray("external replacement"));
    }
    void trashFailureNeverPermanentlyDeletes() {
        const auto source=temporary_.filePath(QStringLiteral("keep.bin")); QVERIFY(put(source,"keep"));
        ix::FileOperations operations([](const QString &,QString *){return QStringLiteral("unavailable");});
        const auto result=operations.perform(QStringLiteral("delete"),source); QVERIFY(!result.applied && !result.error.isEmpty());
        QCOMPARE(get(source),QByteArray("keep"));
    }
    void batchRenameRetainsMoveWhenCatalogReportsWarning() {
        QTemporaryDir folder;const auto source=folder.filePath(QStringLiteral("source.bin"));
        QVERIFY(put(source,"original"));
        const auto prior=qApp->property("ixStorageData");
        auto restore=qScopeGuard([&]{qApp->setProperty("ixStorageData",prior);});
        qApp->setProperty("ixStorageData",folder.path());
        QVERIFY(put(folder.filePath(QStringLiteral("catalog.json")),"broken"));
        ix::BatchOptions options;options.inputs={source};options.outputDirectory=folder.path();
        options.renameOnly=true;options.namePattern=QStringLiteral("renamed");
        std::atomic_bool cancel=false;
        const auto results=ix::BatchProcessor::run(options,cancel);
        QCOMPARE(results.size(),1);QVERIFY(results[0].moved);QVERIFY(results[0].error.isEmpty());
        QVERIFY(!results[0].warning.isEmpty());
        QVERIFY(!QFileInfo::exists(source));QCOMPARE(get(results[0].output),QByteArray("original"));
    }
    void directMoveSeparatesCatalogWarningFromFailure() {
        QTemporaryDir folder;
        const auto prior=qApp->property("ixStorageData");
        const auto restore=qScopeGuard([&] { qApp->setProperty("ixStorageData",prior); });
        qApp->setProperty("ixStorageData",folder.path());
        const auto source=folder.filePath(QStringLiteral("source")), target=folder.filePath(QStringLiteral("target"));
        QVERIFY(put(source,"source bytes")); QVERIFY(put(folder.filePath(QStringLiteral("catalog.json")),"broken"));
        const auto result=ix::FileOperations().perform(QStringLiteral("move"),source,target);
        QVERIFY(result.applied); QVERIFY(result.error.isEmpty()); QVERIFY(!result.warning.isEmpty());
        QVERIFY(!result.sourceRevision.isEmpty()); QCOMPARE(result.targetRevision,ix::imageFileKey(target));
        QVERIFY(!QFileInfo::exists(source)); QCOMPARE(get(target),QByteArray("source bytes"));
    }
    void saveGuardCancelsAtomicReplacement_data() {
        QTest::addColumn<bool>("exists");QTest::newRow("create")<<false;QTest::newRow("replace")<<true;
    }
    void saveRejectsNonFileTargets() {
        QTemporaryDir folder; const auto target=folder.filePath(QStringLiteral("directory.png"));
        QVERIFY(QDir().mkpath(target));
        ix::ImageDocument image;image.pixels=QImage(4,3,QImage::Format_RGB32);image.pixels.fill(Qt::blue);
        QVERIFY(!ix::CodecRegistry().save(image,target,"png",95,true).isEmpty());
        QVERIFY(QFileInfo(target).isDir());
#ifdef Q_OS_UNIX
        const auto original=folder.filePath(QStringLiteral("original.png")), link=folder.filePath(QStringLiteral("link.png"));
        QVERIFY(put(original,"original bytes"));QVERIFY(QFile::link(original,link));
        QVERIFY(!ix::CodecRegistry().save(image,link,"png",95,true).isEmpty());
        QCOMPARE(get(original),QByteArray("original bytes"));QVERIFY(QFileInfo(link).isSymLink());
#endif
    }
    void saveGuardCancelsAtomicReplacement() {
        QFETCH(bool,exists); QTemporaryDir folder;const auto path=folder.filePath(QStringLiteral("output.png"));
        if(exists) QVERIFY(put(path,"original bytes"));
        ix::ImageDocument image;image.pixels=QImage(40,30,QImage::Format_RGB32);image.pixels.fill(Qt::green);
        const auto expected=exists?ix::imageFileKey(path):QString();
        bool called=false;
        auto error=ix::CodecRegistry().save(image,path,"png",95,true,expected,[&]{called=true;return QStringLiteral("cancelled");});
        QVERIFY(called && !error.isEmpty());QCOMPARE(QFileInfo::exists(path),exists);
        if(exists) QCOMPARE(get(path),QByteArray("original bytes"));
    }
};
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("--profile-rename"))) {
        QTemporaryDir folder;
        if (!folder.isValid()) return 2;
        app.setProperty("ixStorageData", folder.filePath(QStringLiteral("data")));
        auto source=folder.filePath(QStringLiteral("source.bin"));
        auto target=folder.filePath(QStringLiteral("target.bin"));
        QFile payload(source);
        if (!payload.open(QIODevice::WriteOnly)) return 3;
        const QByteArray chunk(1024*1024,'x');
        for(int i=0;i<64;++i) if(payload.write(chunk)!=chunk.size()) return 3;
        payload.close();
        QJsonArray hashTimes,renameTimes;
        ix::FileOperations operations;
        for(int i=0;i<5;++i) {
            QElapsedTimer timer;timer.start();
            if(ix::sha256File(source).isEmpty()) return 4;
            hashTimes.append(timer.nsecsElapsed()/1e6);
            timer.restart();const auto result=operations.perform(QStringLiteral("move"),source,target);
            renameTimes.append(timer.nsecsElapsed()/1e6);
            if(!result.applied || !result.error.isEmpty()) return 5;
            source.swap(target);
        }
        const QJsonObject report{{QStringLiteral("bytes"),64*1024*1024},
            {QStringLiteral("removed_hash_component_ms"),hashTimes},{QStringLiteral("current_rename_ms"),renameTimes},
            {QStringLiteral("note"),QStringLiteral("Warm filesystem, same-volume temporary file, empty metadata catalog. Separate SHA-256 component versus current direct rename; not an old/new application benchmark.")}};
        QFile output(app.arguments().value(app.arguments().indexOf(QStringLiteral("--profile-rename"))+1));
        if(!output.open(QIODevice::WriteOnly)) return 6;
        return output.write(QJsonDocument(report).toJson())>0?0:6;
    }
    FileOperationTests tests;
    return QTest::qExec(&tests,argc,argv);
}
#include "file_operations_ixview.moc"

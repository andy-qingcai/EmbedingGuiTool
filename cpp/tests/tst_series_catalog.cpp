#include "tools/plot/domain/SeriesCatalog.h"

#include <QFile>
#include <QStringList>
#include <QtTest>

#ifndef EGT_CPP_SOURCE_DIR
#define EGT_CPP_SOURCE_DIR ""
#endif

using egt::plot::SeriesCatalog;
using egt::plot::SeriesMeta;

class TestSeriesCatalog : public QObject {
    Q_OBJECT
private slots:
    void duplicateNamesInDifferentSourcesStayDistinct();
    void slotsAreStableAcrossRepeatedLookups();
    void defaultCapacityGoesBeyondTheOldEightSeries();
    void slotAllocationHonoursTheConfiguredMaximum();
    void displayMetadataIsStoredPerSlot();
    void unknownAndReleasedSlotsRejectUpdates();
    void removingASourceKeepsSlotsAndMetadata();
    void inactiveSlotsAreReusedOnlyExplicitly();
    void explicitReleaseReusesTheLowestFreeSlot();
    void reactivationKeepsTheSlotAndDisplayMetadata();
    void clearingRestartsAllocationAtZero();
    void negativeLocalIndexIsRejected();
    void domainHasNoQtGuiDependency();
};

void TestSeriesCatalog::duplicateNamesInDifferentSourcesStayDistinct()
{
    SeriesCatalog catalog;
    const int first = catalog.slotFor(QStringLiteral("serial-A"), 0,
                                      QStringLiteral("temperature"));
    const int second = catalog.slotFor(QStringLiteral("serial-B"), 0,
                                       QStringLiteral("temperature"));
    QCOMPARE(first, 0);
    QCOMPARE(second, 1);
    QVERIFY(first != second);
    QCOMPARE(catalog.meta(first).name, QStringLiteral("temperature"));
    QCOMPARE(catalog.meta(second).name, QStringLiteral("temperature"));
    QCOMPARE(catalog.meta(first).sourceId, QStringLiteral("serial-A"));
    QCOMPARE(catalog.meta(second).sourceId, QStringLiteral("serial-B"));
    QCOMPARE(catalog.meta(first).localIndex, 0);
    QCOMPARE(catalog.find(QStringLiteral("serial-A"), 0), first);
    QCOMPARE(catalog.find(QStringLiteral("serial-B"), 0), second);

    // The same source can repeat a name on a different local index, too.
    const int third = catalog.slotFor(QStringLiteral("serial-A"), 1,
                                      QStringLiteral("temperature"));
    QCOMPARE(third, 2);
    QCOMPARE(catalog.size(), 3);
}

void TestSeriesCatalog::slotsAreStableAcrossRepeatedLookups()
{
    SeriesCatalog catalog;
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("x")), 0);
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 1, QStringLiteral("y")), 1);
    QCOMPARE(catalog.slotFor(QStringLiteral("B"), 0, QStringLiteral("z")), 2);

    // A repeated lookup never allocates and never renames.
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("ignored")), 0);
    QCOMPARE(catalog.meta(0).name, QStringLiteral("x"));
    QCOMPARE(catalog.size(), 3);
    QCOMPARE(catalog.activeCount(), 3);
    QVERIFY(!catalog.isEmpty());
    QVERIFY(!catalog.isFull());

    const QList<SeriesMeta> all = catalog.allSlots();
    QCOMPARE(all.size(), 3);
    QCOMPARE(all.at(0).slot, 0);
    QCOMPARE(all.at(1).slot, 1);
    QCOMPARE(all.at(2).slot, 2);
    QCOMPARE(all.at(0).sourceId, QStringLiteral("A"));
    QCOMPARE(all.at(2).sourceId, QStringLiteral("B"));

    const QList<SeriesMeta> sourceA = catalog.slotsForSource(QStringLiteral("A"));
    QCOMPARE(sourceA.size(), 2);
    QCOMPARE(sourceA.at(0).localIndex, 0);
    QCOMPARE(sourceA.at(1).localIndex, 1);
}

void TestSeriesCatalog::defaultCapacityGoesBeyondTheOldEightSeries()
{
    SeriesCatalog catalog;
    QVERIFY(catalog.maxSlots() >= 32);
    for (int index = 0; index < 32; ++index) {
        QCOMPARE(catalog.slotFor(QStringLiteral("source"), index,
                                 QStringLiteral("s%1").arg(index)),
                 index);
    }
    QCOMPARE(catalog.size(), 32);
    QCOMPARE(catalog.activeCount(), 32);
    // Slot 7..31 are the ones the old fixed palette could not address.
    QVERIFY(catalog.meta(8).active);
    QVERIFY(catalog.meta(31).active);
}

void TestSeriesCatalog::slotAllocationHonoursTheConfiguredMaximum()
{
    SeriesCatalog catalog(3);
    QCOMPARE(catalog.maxSlots(), 3);
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("a")), 0);
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 1, QStringLiteral("b")), 1);
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 2, QStringLiteral("c")), 2);
    QVERIFY(catalog.isFull());
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 3, QStringLiteral("d")),
             SeriesCatalog::kInvalidSlot);
    QCOMPARE(catalog.size(), 3);
    QVERIFY(!catalog.contains(QStringLiteral("A"), 3));

    // The bound is configurable, but a catalog always accepts at least one slot.
    SeriesCatalog clamped(0);
    QCOMPARE(clamped.maxSlots(), 1);
    QCOMPARE(clamped.slotFor(QStringLiteral("A"), 0, QStringLiteral("a")), 0);
    QCOMPARE(clamped.slotFor(QStringLiteral("A"), 1, QStringLiteral("b")),
             SeriesCatalog::kInvalidSlot);
}

void TestSeriesCatalog::displayMetadataIsStoredPerSlot()
{
    SeriesCatalog catalog;
    const int slot = catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("temp"));
    const int other = catalog.slotFor(QStringLiteral("B"), 0, QStringLiteral("rh"));
    QCOMPARE(catalog.meta(slot).slot, slot);
    QVERIFY(catalog.meta(slot).active);
    QVERIFY(catalog.meta(slot).visible);
    QCOMPARE(catalog.meta(slot).colorIndex, slot);
    QCOMPARE(catalog.meta(slot).gain, 1.0);
    QCOMPARE(catalog.meta(slot).offset, 0.0);

    QVERIFY(catalog.setVisible(slot, false));
    QVERIFY(!catalog.meta(slot).visible);
    QVERIFY(catalog.setColorIndex(slot, 7));
    QCOMPARE(catalog.meta(slot).colorIndex, 7);
    QVERIFY(catalog.setTransform(slot, 2.5, -3.25));
    QCOMPARE(catalog.meta(slot).gain, 2.5);
    QCOMPARE(catalog.meta(slot).offset, -3.25);
    QVERIFY(catalog.setName(slot, QStringLiteral("renamed")));
    QCOMPARE(catalog.meta(slot).name, QStringLiteral("renamed"));

    // A change on one slot must not leak into a neighbouring one.
    QVERIFY(catalog.meta(other).visible);
    QCOMPARE(catalog.meta(other).colorIndex, other);
    QCOMPARE(catalog.meta(other).gain, 1.0);
    QCOMPARE(catalog.meta(other).offset, 0.0);
    QCOMPARE(catalog.meta(other).name, QStringLiteral("rh"));
}

void TestSeriesCatalog::unknownAndReleasedSlotsRejectUpdates()
{
    SeriesCatalog catalog;
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("a")), 0);

    QVERIFY(!catalog.setVisible(42, false));
    QVERIFY(!catalog.setColorIndex(42, 1));
    QVERIFY(!catalog.setTransform(42, 2.0, 3.0));
    QVERIFY(!catalog.setName(42, QStringLiteral("x")));
    // Negative palette indices are not representable.
    QVERIFY(!catalog.setColorIndex(0, -1));
    QCOMPARE(catalog.meta(0).colorIndex, 0);

    const SeriesMeta missing = catalog.meta(42);
    QCOMPARE(missing.slot, SeriesCatalog::kInvalidSlot);
    QVERIFY(!missing.active);
    QVERIFY(missing.sourceId.isEmpty());
    QCOMPARE(catalog.meta(-1).slot, SeriesCatalog::kInvalidSlot);

    // A released slot is unknown again, so updates fail instead of resurrecting it.
    QVERIFY(catalog.removeSlot(0));
    QVERIFY(!catalog.setVisible(0, true));
    QVERIFY(!catalog.isActive(0));
    QCOMPARE(catalog.meta(0).slot, SeriesCatalog::kInvalidSlot);
}

void TestSeriesCatalog::removingASourceKeepsSlotsAndMetadata()
{
    SeriesCatalog catalog;
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("a0")), 0);
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 1, QStringLiteral("a1")), 1);
    const int b0 = catalog.slotFor(QStringLiteral("B"), 0, QStringLiteral("b0"));
    const int b1 = catalog.slotFor(QStringLiteral("B"), 1, QStringLiteral("b1"));
    QCOMPARE(b0, 2);
    QCOMPARE(b1, 3);

    QCOMPARE(catalog.removeSource(QStringLiteral("A")), 2);
    QCOMPARE(catalog.removeSource(QStringLiteral("A")), 0); // idempotent
    QCOMPARE(catalog.removeSource(QStringLiteral("missing")), 0);

    // Nothing is renumbered and nothing is dropped: slots are chart indexes.
    QCOMPARE(catalog.size(), 4);
    QCOMPARE(catalog.activeCount(), 2);
    QVERIFY(!catalog.isActive(0));
    QVERIFY(!catalog.isActive(1));
    QVERIFY(catalog.isActive(b0));
    QVERIFY(catalog.isActive(b1));
    QCOMPARE(catalog.meta(0).slot, 0);
    QCOMPARE(catalog.meta(0).name, QStringLiteral("a0"));
    QCOMPARE(catalog.meta(1).name, QStringLiteral("a1"));
    QCOMPARE(catalog.meta(b0).slot, b0);
    QCOMPARE(catalog.meta(b1).slot, b1);
    QCOMPARE(catalog.meta(b0).name, QStringLiteral("b0"));

    // Identity survives removal: find still resolves the retained entry.
    QCOMPARE(catalog.find(QStringLiteral("A"), 0), 0);
    QCOMPARE(catalog.find(QStringLiteral("A"), 1), 1);
    QCOMPARE(catalog.slotsForSource(QStringLiteral("A")).size(), 2);
    QCOMPARE(catalog.allSlots().size(), 4);
}

void TestSeriesCatalog::inactiveSlotsAreReusedOnlyExplicitly()
{
    SeriesCatalog catalog(2);
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("a0")), 0);
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 1, QStringLiteral("a1")), 1);
    QCOMPARE(catalog.removeSource(QStringLiteral("A")), 2);
    QVERIFY(catalog.isFull());

    // Inactive slots still belong to A: a different series must not inherit
    // them just because the catalog is full.
    QCOMPARE(catalog.slotFor(QStringLiteral("B"), 0, QStringLiteral("b0")),
             SeriesCatalog::kInvalidSlot);
    QCOMPARE(catalog.size(), 2);
    QCOMPARE(catalog.find(QStringLiteral("B"), 0), SeriesCatalog::kInvalidSlot);

    // One explicit release makes exactly one slot reusable.
    QVERIFY(catalog.removeSlot(1));
    QVERIFY(!catalog.isFull());
    QCOMPARE(catalog.slotFor(QStringLiteral("B"), 0, QStringLiteral("b0")), 1);
    QCOMPARE(catalog.meta(1).sourceId, QStringLiteral("B"));
    QCOMPARE(catalog.meta(1).name, QStringLiteral("b0"));
    QVERIFY(catalog.meta(1).active);
    QCOMPARE(catalog.meta(0).sourceId, QStringLiteral("A"));
    QVERIFY(!catalog.meta(0).active);
}

void TestSeriesCatalog::explicitReleaseReusesTheLowestFreeSlot()
{
    SeriesCatalog catalog;
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("a")), 0);
    QCOMPARE(catalog.slotFor(QStringLiteral("B"), 0, QStringLiteral("b")), 1);
    QCOMPARE(catalog.slotFor(QStringLiteral("C"), 0, QStringLiteral("c")), 2);
    QVERIFY(catalog.removeSlot(2));
    QVERIFY(catalog.removeSlot(1));
    QCOMPARE(catalog.size(), 1);
    QCOMPARE(catalog.find(QStringLiteral("B"), 0), SeriesCatalog::kInvalidSlot);
    QCOMPARE(catalog.meta(1).slot, SeriesCatalog::kInvalidSlot);

    // Lowest released slot first; the untouched series keeps its slot.
    QCOMPARE(catalog.slotFor(QStringLiteral("D"), 0, QStringLiteral("d")), 1);
    QCOMPARE(catalog.slotFor(QStringLiteral("E"), 0, QStringLiteral("e")), 2);
    QCOMPARE(catalog.find(QStringLiteral("A"), 0), 0);
    QCOMPARE(catalog.meta(0).sourceId, QStringLiteral("A"));
    QCOMPARE(catalog.meta(0).name, QStringLiteral("a"));
    QCOMPARE(catalog.meta(1).sourceId, QStringLiteral("D"));
    QCOMPARE(catalog.meta(2).sourceId, QStringLiteral("E"));
    QVERIFY(!catalog.removeSlot(99));
    QVERIFY(!catalog.removeSlot(-1));
}

void TestSeriesCatalog::reactivationKeepsTheSlotAndDisplayMetadata()
{
    SeriesCatalog catalog;
    const int slot = catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("temp"));
    QVERIFY(catalog.setVisible(slot, false));
    QVERIFY(catalog.setColorIndex(slot, 5));
    QVERIFY(catalog.setTransform(slot, 3.0, 0.5));
    QCOMPARE(catalog.removeSource(QStringLiteral("A")), 1);

    // New data from the same identity comes back to the same slot and keeps
    // the user's display choices.
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("ignored")), slot);
    QVERIFY(catalog.isActive(slot));
    QCOMPARE(catalog.activeCount(), 1);
    QCOMPARE(catalog.meta(slot).name, QStringLiteral("temp"));
    QVERIFY(!catalog.meta(slot).visible);
    QCOMPARE(catalog.meta(slot).colorIndex, 5);
    QCOMPARE(catalog.meta(slot).gain, 3.0);
    QCOMPARE(catalog.meta(slot).offset, 0.5);
}

void TestSeriesCatalog::clearingRestartsAllocationAtZero()
{
    SeriesCatalog catalog;
    catalog.slotFor(QStringLiteral("A"), 0, QStringLiteral("a"));
    catalog.slotFor(QStringLiteral("A"), 1, QStringLiteral("b"));
    QVERIFY(catalog.removeSlot(0));
    catalog.clear();

    QCOMPARE(catalog.size(), 0);
    QCOMPARE(catalog.activeCount(), 0);
    QVERIFY(catalog.isEmpty());
    QVERIFY(!catalog.isFull());
    QVERIFY(catalog.allSlots().isEmpty());
    QVERIFY(catalog.slotsForSource(QStringLiteral("A")).isEmpty());
    QCOMPARE(catalog.find(QStringLiteral("A"), 1), SeriesCatalog::kInvalidSlot);
    QCOMPARE(catalog.meta(1).slot, SeriesCatalog::kInvalidSlot);
    QCOMPARE(catalog.slotFor(QStringLiteral("X"), 0, QStringLiteral("x")), 0);
}

void TestSeriesCatalog::negativeLocalIndexIsRejected()
{
    SeriesCatalog catalog;
    QCOMPARE(catalog.slotFor(QStringLiteral("A"), -1, QStringLiteral("bad")),
             SeriesCatalog::kInvalidSlot);
    QCOMPARE(catalog.find(QStringLiteral("A"), -1), SeriesCatalog::kInvalidSlot);
    QVERIFY(!catalog.contains(QStringLiteral("A"), -1));
    QVERIFY(catalog.isEmpty());
}

void TestSeriesCatalog::domainHasNoQtGuiDependency()
{
    // The catalog is a domain object: only QtCore value types are allowed, so
    // it can be tested and reused without a GUI. Scanning the includes of the
    // two production files keeps that promise from rotting.
    const QString root = QStringLiteral(EGT_CPP_SOURCE_DIR);
    QVERIFY(!root.isEmpty());
    const QStringList files = {QStringLiteral("tools/plot/domain/SeriesCatalog.h"),
                               QStringLiteral("tools/plot/domain/SeriesCatalog.cpp")};
    const QStringList forbidden = {QStringLiteral("QtGui"), QStringLiteral("QColor"),
                                   QStringLiteral("QWidget"), QStringLiteral("QApplication"),
                                   QStringLiteral("QPainter")};
    int includeCount = 0;
    for (const QString &relative : files) {
        QFile file(root + QLatin1Char('/') + relative);
        QVERIFY2(file.open(QIODevice::ReadOnly | QIODevice::Text),
                 qPrintable(file.fileName()));
        const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
        for (const QString &line : lines) {
            const QString trimmed = line.trimmed();
            if (!trimmed.startsWith(QStringLiteral("#include"))) {
                continue;
            }
            ++includeCount;
            for (const QString &token : forbidden) {
                QVERIFY2(!trimmed.contains(token),
                         qPrintable(relative + QStringLiteral(": ") + trimmed));
            }
        }
    }
    QVERIFY(includeCount > 0);

    // There is no byte serialization in this domain object, so no operation can
    // depend on host endianness.
}

QTEST_GUILESS_MAIN(TestSeriesCatalog)
#include "tst_series_catalog.moc"

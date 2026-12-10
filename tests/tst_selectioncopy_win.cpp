#include "platform/selectioncopy_win.h"

#include <QtTest>

class TestSelectionCopyWin : public QObject
{
    Q_OBJECT

private slots:
    void matchesDesktopExecutable()
    {
        using SelectionCopy::isHerdrDesktop;
        QVERIFY(isHerdrDesktop(uR"(C:\Programs\herdr-app\herdr-app.exe)"));
        QVERIFY(isHerdrDesktop(uR"(D:\Portable\Herdr-App.EXE)"));
        QVERIFY(!isHerdrDesktop(uR"(C:\Programs\herdr-core\herdr-core.exe)"));
        QVERIFY(!isHerdrDesktop(uR"(C:\Programs\herdr-app.exe\other.exe)"));
        QVERIFY(!isHerdrDesktop(uR"(C:\Programs\other-herdr-app.exe)"));
        QVERIFY(!isHerdrDesktop(QStringView{}));
    }

    void emitsOneCopyChord_data()
    {
        QTest::addColumn<bool>("withShift");
        QTest::addColumn<QList<int>>("virtualKeys");
        QTest::newRow("default") << false << QList<int>{VK_CONTROL, 'C', 'C', VK_CONTROL};
        QTest::newRow("herdr") << true
                             << QList<int>{VK_CONTROL, VK_SHIFT, 'C', 'C', VK_SHIFT, VK_CONTROL};
    }

    void emitsOneCopyChord()
    {
        QFETCH(bool, withShift);
        QFETCH(QList<int>, virtualKeys);
        const auto keys = SelectionCopy::copyKeys(withShift);
        QCOMPARE(keys.count, UINT(virtualKeys.size()));
        for (UINT i = 0; i < keys.count; ++i) {
            QCOMPARE(keys.events[i].type, DWORD(INPUT_KEYBOARD));
            QCOMPARE(keys.events[i].ki.wVk, WORD(virtualKeys.at(i)));
            const DWORD flags = i < keys.count / 2 ? 0 : KEYEVENTF_KEYUP;
            QCOMPARE(keys.events[i].ki.dwFlags, flags);
        }
    }
};

QTEST_GUILESS_MAIN(TestSelectionCopyWin)
#include "tst_selectioncopy_win.moc"

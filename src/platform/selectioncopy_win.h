#pragma once

#include <QStringView>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace SelectionCopy {

struct Keys
{
    INPUT events[6] = {};
    UINT count = 0;
};

bool isHerdrDesktop(QStringView imagePath);
Keys copyKeys(bool withShift);

} // namespace SelectionCopy
